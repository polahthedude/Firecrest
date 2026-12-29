#include "falcon/render/block_models.hpp"
#include "falcon/world/mesher.hpp"
#include "falcon/render/block_entity_quads.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <tuple>
#include <utility>
#include <cstdio>
#include <cstdlib>

namespace falcon {
using nlohmann::json;

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string stripNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

Image blank(int size, std::uint32_t rgba) {
    Image image;
    image.width = size;
    image.height = size;
    image.rgba.resize(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4);
    for (std::size_t i = 0; i < image.rgba.size(); i += 4) {
        image.rgba[i] = static_cast<unsigned char>(rgba >> 24);
        image.rgba[i + 1] = static_cast<unsigned char>(rgba >> 16);
        image.rgba[i + 2] = static_cast<unsigned char>(rgba >> 8);
        image.rgba[i + 3] = static_cast<unsigned char>(rgba);
    }
    return image;
}

constexpr const char* kPlainPicture = "firecrest/plain";  // (made here, all white: plainLayer)

// The game's "missing texture": magenta and black squares.
Image missingTile(int size) {
    Image image = blank(size, 0x000000FF);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            if (((x * 2 / size) + (y * 2 / size)) % 2 == 0) {
                unsigned char* p = &image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4];
                p[0] = 0xF8;
                p[1] = 0x00;
                p[2] = 0xF8;
            }
        }
    }
    return image;
}

// The top square of a picture that may be a strip of animation frames.
Image firstFrame(const Image& image) {
    if (image.width == image.height || image.width <= 0 || image.height < image.width) return image;
    Image frame;
    frame.width = image.width;
    frame.height = image.width;
    frame.rgba.assign(image.rgba.begin(), image.rgba.begin() + static_cast<std::ptrdiff_t>(static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.width) * 4));
    return frame;
}

Image resizeNearest(const Image& image, int size) {
    if (image.width == size && image.height == size) return image;
    Image out = blank(size, 0);
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const int sx = std::min(image.width - 1, x * image.width / size);
            const int sy = std::min(image.height - 1, y * image.height / size);
            std::copy_n(&image.rgba[(static_cast<std::size_t>(sy) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(sx)) * 4], 4,
                        &out.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4]);
        }
    }
    return out;
}

// Mip levels below a block picture (the game's default "Mipmap Levels" is 4: 16, 8, 4, 2, 1 pixels for a 16 px texture).
constexpr int kMipLevels = 4;

RenderType classify(const Image& image) {
    bool anyClear = false;
    for (std::size_t i = 3; i < image.rgba.size(); i += 4) {
        const unsigned char a = image.rgba[i];
        if (a == 255) continue;
        if (a != 0) return RenderType::Translucent;
        anyClear = true;
    }
    return anyClear ? RenderType::Cutout : RenderType::Opaque;
}

ResourceLocation locationOf(std::string name, const char* folder, const char* extension) {
    std::string ns = "minecraft";
    const std::size_t colon = name.find(':');
    if (colon != std::string::npos) {
        ns = name.substr(0, colon);
        name.erase(0, colon + 1);
    }
    return ResourceLocation(ns, std::string(folder) + name + extension);
}

// The corner tables of the game's model baker: for every face, its four corners in counter-clockwise order seen from
// outside, each as (x, y, z) choosing the element's minimum (0) or maximum (1) on that axis.
struct FaceCorners {
    int sel[4][3];
};
constexpr FaceCorners kCorners[kFaceCount] = {
    /* east  */ {{{1, 1, 1}, {1, 0, 1}, {1, 0, 0}, {1, 1, 0}}},
    /* west  */ {{{0, 1, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}}},
    /* up    */ {{{0, 1, 0}, {0, 1, 1}, {1, 1, 1}, {1, 1, 0}}},
    /* down  */ {{{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}}},
    /* south */ {{{0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}}},
    /* north */ {{{1, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, 1, 0}}},
};

int faceFromName(const std::string& name) {
    if (name == "east") return kEast;
    if (name == "west") return kWest;
    if (name == "up") return kUp;
    if (name == "down") return kDown;
    if (name == "south") return kSouth;
    if (name == "north") return kNorth;
    return -1;
}

using Vec3 = std::array<double, 3>;

// Rotation of a point about an axis through `origin`, angle in degrees (positive: counter-clockwise looking down the axis).
Vec3 rotateAbout(Vec3 p, const Vec3& origin, int axis, double degrees, bool rescale) {
    const double a = degrees * kPi / 180.0;
    const double c = std::cos(a);
    const double s = std::sin(a);
    for (int i = 0; i < 3; ++i) p[static_cast<std::size_t>(i)] -= origin[static_cast<std::size_t>(i)];
    const int i1 = (axis + 1) % 3;  // the two other axes, in right-handed order
    const int i2 = (axis + 2) % 3;
    const double u = p[static_cast<std::size_t>(i1)];
    const double v = p[static_cast<std::size_t>(i2)];
    p[static_cast<std::size_t>(i1)] = u * c - v * s;
    p[static_cast<std::size_t>(i2)] = u * s + v * c;
    if (rescale) {
        const double k = 1.0 / std::max(0.1, std::abs(c));
        p[static_cast<std::size_t>(i1)] *= k;
        p[static_cast<std::size_t>(i2)] *= k;
    }
    for (int i = 0; i < 3; ++i) p[static_cast<std::size_t>(i)] += origin[static_cast<std::size_t>(i)];
    return p;
}

// A blockstate variant's rotation: x first, then y (the game's order). y turns clockwise seen from above (north -> east),
// x turns the north face towards the bottom.
Vec3 variantRotate(Vec3 p, int xDeg, int yDeg) {
    for (double& c : p) c -= 0.5;
    if (xDeg != 0) {
        const double a = xDeg * kPi / 180.0;
        const double c = std::cos(a);
        const double s = std::sin(a);
        const double y = p[1] * c + p[2] * s;
        const double z = -p[1] * s + p[2] * c;
        p[1] = y;
        p[2] = z;
    }
    if (yDeg != 0) {
        const double a = yDeg * kPi / 180.0;
        const double c = std::cos(a);
        const double s = std::sin(a);
        const double x = p[0] * c - p[2] * s;
        const double z = p[0] * s + p[2] * c;
        p[0] = x;
        p[2] = z;
    }
    for (double& c : p) c += 0.5;
    return p;
}

int nearestFace(const Vec3& n) {
    const double ax = std::abs(n[0]), ay = std::abs(n[1]), az = std::abs(n[2]);
    if (ay >= ax && ay >= az) return n[1] >= 0 ? kUp : kDown;
    if (ax >= az) return n[0] >= 0 ? kEast : kWest;
    return n[2] >= 0 ? kSouth : kNorth;
}

// The default picture region of a face when the model gives none: where the face sits in the block, in 1/16.
std::array<double, 4> defaultUv(int face, const Vec3& from, const Vec3& to) {
    switch (face) {
        case kDown: return {from[0], 16 - to[2], to[0], 16 - from[2]};
        case kUp: return {from[0], from[2], to[0], to[2]};
        case kNorth: return {16 - to[0], 16 - to[1], 16 - from[0], 16 - from[1]};
        case kSouth: return {from[0], 16 - to[1], to[0], 16 - from[1]};
        case kWest: return {from[2], 16 - to[1], to[2], 16 - from[1]};
        default: return {16 - to[2], 16 - to[1], 16 - from[2], 16 - from[1]};  // east
    }
}

// The picture coordinates a point of a face has when the picture is locked to the world (uvlock), in 1/16.
void lockedUv(int face, const Vec3& p, double& u, double& v) {
    const double x = p[0] * 16, y = p[1] * 16, z = p[2] * 16;
    switch (face) {
        case kDown: u = x; v = 16 - z; break;
        case kUp: u = x; v = z; break;
        case kNorth: u = 16 - x; v = 16 - y; break;
        case kSouth: u = x; v = 16 - y; break;
        case kWest: u = z; v = 16 - y; break;
        default: u = 16 - z; v = 16 - y; break;  // east
    }
}

bool nearly(double a, double b) { return std::abs(a - b) < 1e-4; }

}  // namespace

struct BlockModels::RawModel {
    std::map<std::string, std::string> textures;  // merged: the child's entries win over its parents'
    std::shared_ptr<json> elements;               // the nearest ancestor's "elements" (null: none)
    std::map<std::string, DisplayTransform> display;  // merged per context: the child's entry replaces its parent's
    bool generated = false;
    bool builtinEntity = false;
    std::string guiLight;  // "" until some model in the chain says
    bool ambientOcclusion = true;  // "ambientocclusion": inherited from the parent unless the model sets it (block/cross turns it off)
};

TintSource tintSourceOf(const std::string& n) {
    if (n == "grass_block" || n == "short_grass" || n == "tall_grass" || n == "fern" || n == "large_fern" || n == "sugar_cane" ||
        n == "potted_fern" || n == "bush" || n == "pink_petals" || n == "wildflowers") {  // (those two: their stalks, the only faces of theirs that ask for one)
        return TintSource::Grass;
    }
    if (n == "water" || n == "water_cauldron" || n == "bubble_column") return TintSource::Water;
    if (n == "short_dry_grass" || n == "tall_dry_grass" || n == "leaf_litter") return TintSource::DryFoliage;
    if (n == "birch_leaves" || n == "spruce_leaves" || n == "lily_pad" || n == "attached_melon_stem" || n == "attached_pumpkin_stem") return TintSource::Constant;
    if (n == "vine" || n == "oak_leaves" || n == "jungle_leaves" || n == "acacia_leaves" || n == "dark_oak_leaves" || n == "mangrove_leaves") {
        return TintSource::Foliage;
    }
    return TintSource::None;  // (cherry and pale oak leaves too: their model asks for a tint, and the game has none for them)
}

namespace {
std::uint32_t constantTint(const std::string& n) {
    if (n == "birch_leaves") return 0x80A755;
    if (n == "spruce_leaves") return 0x619961;
    if (n == "lily_pad") return 0x208030;
    if (n.starts_with("attached_")) return 0xE0C71C;
    return 0xFFFFFF;
}
// (a colour map: kept as RGB, 3 bytes a pixel, its alpha dropped when it was read: colorMap)
std::uint32_t pixel(const Image& map, int x, int y) {
    x = std::clamp(x, 0, map.width - 1);
    y = std::clamp(y, 0, map.height - 1);
    const unsigned char* p = &map.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(map.width) + static_cast<std::size_t>(x)) * 3];
    return (static_cast<std::uint32_t>(p[0]) << 16) | (static_cast<std::uint32_t>(p[1]) << 8) | p[2];
}
Image colorMap(const ResourceManager& resources, const char* name) {
    const auto bytes = resources.readBytes(locationOf(name, "textures/colormap/", ".png"));
    if (!bytes) return {};
    auto image = decodePng(*bytes);
    if (!image) return {};
    const std::size_t n = static_cast<std::size_t>(image->width) * static_cast<std::size_t>(image->height);
    for (std::size_t i = 0; i < n; ++i) std::copy_n(&image->rgba[i * 4], 3, &image->rgba[i * 3]);  // (RGB only: the maps are 256 KB each as RGBA)
    image->rgba.resize(n * 3);
    image->rgba.shrink_to_fit();
    return std::move(*image);
}
std::uint32_t climateColor(const Image& map, double temperature, double downfall, std::uint32_t without) {
    if (map.empty()) return without;
    temperature = std::clamp(temperature, 0.0, 1.0);
    downfall = std::clamp(downfall, 0.0, 1.0) * temperature;
    return pixel(map, static_cast<int>((1.0 - temperature) * (map.width - 1)), static_cast<int>((1.0 - downfall) * (map.height - 1)));
}
}  // namespace

BlockModels::BlockModels(const ResourceManager& resources, const BlockRegistry& registry)
    : resources_(resources), registry_(registry) {
    if (std::getenv("FALCON_LOW_MEM") != nullptr) cardReader_ = std::make_unique<PriorityPool>(1, true);
    slots_ = std::make_unique<std::atomic<const StateRender*>[]>(registry.stateCount());
    for (std::size_t i = 0; i < registry.stateCount(); ++i) slots_[i].store(nullptr, std::memory_order_relaxed);
    // The size of every layer: the size of the stone picture (16 in the game, bigger in a high-resolution pack).
    if (const auto bytes = resources_.readBytes(locationOf("block/stone", "textures/", ".png"))) {
        if (const auto stone = decodePng(*bytes); stone && stone->width > 0) tile_ = stone->width;
    }
    // Layer 0 is the "missing" picture.
    layerMips_.push_back(generateMipLevels(missingTile(tile_), kMipLevels, MipmapStrategy::Mean));
    layerTypes_.push_back(RenderType::Opaque);
    layerOf_["missingno"] = 0;
    pendingFlag_.store(true);
    plainLayer_ = layerFor(kPlainPicture);

    grassMap_ = colorMap(resources_, "grass");
    foliageMap_ = colorMap(resources_, "foliage");
    dryFoliageMap_ = colorMap(resources_, "dry_foliage");
    plainsGrass_ = grassColor(0.8, 0.4);
    plainsFoliage_ = foliageColor(0.8, 0.4);
    if (!dryFoliageMap_.empty()) dryFoliage_ = pixel(dryFoliageMap_, dryFoliageMap_.width / 5, dryFoliageMap_.height / 3);
}

BlockModels::~BlockModels() = default;

// ---------------------------------------------------------------------------------------------------------------
// Pictures

bool BlockModels::addPicture(const std::string& name, Image image, const std::function<bool(const std::string&)>& inUse, std::string& gone) {
#ifdef FALCON_LOW_MEM
    constexpr std::size_t kMost = 64;  // (about 12 KB each)
#else
    constexpr std::size_t kMost = 256;
#endif
    const std::lock_guard<std::mutex> bakeLock(bakeMutex_);
    const std::lock_guard<std::mutex> lock(textureMutex_);
    std::vector<std::pair<std::string, std::uint16_t>> places;
    if (pictures_.count(name) == 0 && pictures_.size() >= kMost) {
        auto oldest = pictures_.end();
        for (auto it = pictures_.begin(); it != pictures_.end(); ++it) {
            if ((oldest == pictures_.end() || it->second.used < oldest->second.used) && !inUse(it->first)) oldest = it;
        }
        if (oldest == pictures_.end()) return false;
        gone = oldest->first;
        pictures_.erase(oldest);
        entityTextureSizes_.erase(gone);
        std::erase_if(bakedModels_, [&](const auto& e) { return e.first.find(gone) != std::string::npos; });
        std::erase_if(heads_, [&](const auto& e) { return e.second == gone; });  // (asked for again when it is seen again)
        std::erase_if(layerOf_, [&](const auto& e) {
            if (!e.first.starts_with(gone + "@")) return false;
            places.emplace_back(name + e.first.substr(gone.size()), e.second);
            return true;
        });
    }
    pictures_[name] = {std::move(image), ++pictureUses_};
    ++picturesChanged_;
    for (const auto& [piece, layer] : places) {  // (its layers go to the new one)
        layerOf_[piece] = makeLayer(piece, layer);
        if (layer < uploaded_) replaced_.push_back(layer);
    }
    return true;
}

bool BlockModels::hasPicture(const std::string& name) const {
    std::lock_guard<std::mutex> lock(textureMutex_);
    return pictures_.count(name) != 0;
}

std::string BlockModels::headPicture(const ItemStack& stack) const {
    if (stack.components.find("profile") == std::string::npos || stack.isEmpty() || stack.type().name != "player_head") return {};
    std::lock_guard<std::mutex> lock(textureMutex_);
    const auto it = heads_.find(stack.components);
    if (it != heads_.end()) {
        const auto picture = pictures_.find(it->second);
        if (picture == pictures_.end()) return {};
        picture->second.used = ++pictureUses_;
        return it->second;
    }
    if (heads_.size() >= 256) heads_.clear();  // ponytail: all at once; those still in sight are asked for again
    heads_.emplace(stack.components, std::string());
    headsWanted_.push_back(stack.components);
    return {};
}

std::vector<std::string> BlockModels::takeHeadsWanted() {
    std::lock_guard<std::mutex> lock(textureMutex_);
    return std::exchange(headsWanted_, {});
}

void BlockModels::setHeadPicture(const std::string& components, const std::string& name) {
    std::lock_guard<std::mutex> lock(textureMutex_);
    heads_[components] = name;
}

std::uint16_t BlockModels::layerFor(const std::string& texture) const {
    const std::string name = stripNamespace(texture);
    std::unique_lock<std::mutex> lock(textureMutex_);
    const auto there = [&] { return layerOf_.count(name) != 0 && (soon_.empty() || soon_.count(name) == 0); };
    if (there()) return layerOf_[name];
    if (layerMips_.size() >= 4000 && layerOf_.count(name) == 0) return 0;
    Layer made = readUnlocked(name, lock);
    if (there()) return layerOf_[name];  // (another thread was as quick)
    if (const auto it = layerOf_.find(name); it != layerOf_.end()) {  // (layerSoon's, wanted now: what is baked goes by its kind)
        soon_.erase(name);
        if (it->second < uploaded_) replaced_.push_back(it->second);
        return putLayer(name, std::move(made), it->second);
    }
    return putLayer(name, std::move(made), -1);
}

std::uint16_t BlockModels::layerSoon(const std::string& texture) const {
    if (!cardReader_) return layerFor(texture);
    const std::string name = stripNamespace(texture);
    std::uint16_t layer = 0;
    {
        const std::lock_guard<std::mutex> lock(textureMutex_);
        if (const auto it = layerOf_.find(name); it != layerOf_.end()) return it->second;
        if (layerMips_.size() >= 4000) return 0;
        Layer none;
        none.mips = generateMipLevels(blank(tile_, 0), kMipLevels, MipmapStrategy::Mean);
        none.kind = RenderType::Cutout;
        layer = putLayer(name, std::move(none), -1);
        soon_.insert(name);
    }
    cardReader_->submit(0.0f, [this, name] { (void)layerFor(name); });
    return layer;
}

void BlockModels::readSoon() const {
    cardReader_->submit(1.0f, [this] {  // (after what is asked for to be seen now)
        std::string name;
        {
            const std::lock_guard<std::mutex> lock(textureMutex_);
            if (soon_.empty() || readingHeld_) return;
            name = *soon_.begin();
        }
        try {
            (void)layerFor(name);
        } catch (const std::bad_alloc&) {  // (its old picture stays)
            log::line("no memory for the picture %s\n", name.c_str());
            const std::lock_guard<std::mutex> lock(textureMutex_);
            soon_.erase(name);
        }
        readSoon();
    });
}

void BlockModels::waitForReader() const {
    if (!cardReader_) return;
    readingHeld_ = true;
    cardReader_->waitIdle();
    readingHeld_ = false;
    const std::lock_guard<std::mutex> lock(textureMutex_);
    if (!soon_.empty()) readSoon();
}

BlockModels::Layer BlockModels::readUnlocked(const std::string& name, std::unique_lock<std::mutex>& lock) const {
    for (;;) {
        const std::uint64_t before = picturesChanged_;
        const int tile = tile_;
        std::optional<Image> own;
        if (const auto it = pictures_.find(name.substr(0, name.find('@'))); it != pictures_.end()) own = it->second.image;
        lock.unlock();
        Layer made;
        try {
            made = readLayer(name, own ? &*own : nullptr, tile);
        } catch (...) {
            lock.lock();
            throw;
        }
        lock.lock();
        if (before == picturesChanged_) return made;
    }
}

std::uint16_t BlockModels::makeLayer(const std::string& name, int replace) const {
    const auto own = pictures_.find(name.substr(0, name.find('@')));
    return putLayer(name, readLayer(name, own != pictures_.end() ? &own->second.image : nullptr, tile_), replace);
}

BlockModels::Layer BlockModels::readLayer(const std::string& name, const Image* own, int size) const {
    Layer made;
    Image tile;
    Image strip;  // the whole picture, when it is a strip of animation frames
    int cell = -1, across = 1;
    std::string file = name;
    int rx = 0, ry = 0, rw = 0, rh = 0;  // "texture@x,y,w,h": that piece of the picture (a face of an entity model), copied pixel for pixel into the
                                         // top left of the tile when it fits (scaled down when not), the rest of the tile repeating its edges
    if (const auto at = name.find('@'); at != std::string::npos) {
        file = name.substr(0, at);
        if (std::sscanf(name.c_str() + at + 1, "%d,%d,%d,%d", &rx, &ry, &rw, &rh) != 4 || rw <= 0 || rh <= 0) rw = rh = 0;
    }
    if (rw > 0) {
        if (const auto bytes = own != nullptr ? std::nullopt : resources_.readBytes(locationOf(file, "textures/", ".png")); bytes || own != nullptr) {
            if (const auto image = bytes ? decodePng(*bytes) : std::optional<Image>(*own); image && !image->empty()) {
                const double s = std::min(1.0, static_cast<double>(size) / std::max(rw, rh));
                const int w = std::max(1, static_cast<int>(std::lround(rw * s))), h = std::max(1, static_cast<int>(std::lround(rh * s)));
                tile = blank(size, 0);
                for (int y = 0; y < size; ++y) {
                    for (int x = 0; x < size; ++x) {
                        const int px = rx + (2 * std::min(x, w - 1) + 1) * rw / (2 * w), py = ry + (2 * std::min(y, h - 1) + 1) * rh / (2 * h);  // (texel middles: no edge row lost)
                        if (px < 0 || py < 0 || px >= image->width || py >= image->height) continue;
                        std::copy_n(&image->rgba[(static_cast<std::size_t>(py) * static_cast<std::size_t>(image->width) + static_cast<std::size_t>(px)) * 4], 4,
                                    &tile.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4]);
                    }
                }
            }
        }
    } else if (const auto hash = name.find('#'); hash != std::string::npos) {
        file = name.substr(0, hash);
        if (std::sscanf(name.c_str() + hash + 1, "%d/%d", &cell, &across) != 2 || across < 1 || cell >= across * across) cell = -1, across = 1;
    }
    if (const auto bytes = rw > 0 ? std::nullopt : resources_.readBytes(locationOf(file, "textures/", ".png"))) {
        if (auto image = decodePng(*bytes); image && !image->empty() && cell >= 0) {
            const int w = image->width / across, h = image->height / across;
            Image piece = blank(w, 0);
            piece.height = h;
            piece.rgba.assign(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4, 0);
            for (int y = 0; y < h; ++y) {
                const std::size_t from = (static_cast<std::size_t>((cell / across) * h + y) * static_cast<std::size_t>(image->width) + static_cast<std::size_t>((cell % across) * w)) * 4;
                std::copy_n(&image->rgba[from], static_cast<std::size_t>(w) * 4, &piece.rgba[static_cast<std::size_t>(y) * static_cast<std::size_t>(w) * 4]);
            }
            tile = resizeNearest(piece, size);
        } else if (image && !image->empty()) {
            tile = resizeNearest(firstFrame(*image), size);
            if (image->height > image->width && image->width > 0) strip = std::move(*image);
        }
    }
    if (name == kPlainPicture) tile = blank(size, 0xFFFFFFFFu);
    const bool missing = tile.empty();
    if (missing) {
        falcon::log::line("block texture %s not found\n", name.c_str());
        tile = missingTile(size);
    }
    made.kind = missing ? RenderType::Opaque : classify(tile);
    // The smaller mip levels, made the way the game makes them: each texture's .png.mcmeta says how ("dark_cutout" for leaves,
    // "strict_cutout" for flowers, "mean" for glass; nothing: cutout if it has transparent texels, else mean). Besides averaging in
    // linear light this keeps the holes of leaves and plants the same size at every distance, and fills the colours of transparent
    // texels so no black mixes into the edges.
    MipmapStrategy strategy = MipmapStrategy::Auto;
    float alphaBias = 0.0f;
    json animation;  // the .mcmeta "animation" section, if there is one
    if (!missing) {
        if (const auto meta = resources_.readText(locationOf(file, "textures/", ".png.mcmeta"))) {
            const json doc = json::parse(*meta, nullptr, false, true);
            if (doc.is_object()) {
                if (const auto a = doc.find("animation"); a != doc.end() && a->is_object()) animation = *a;
                if (const auto t = doc.find("texture"); t != doc.end() && t->is_object()) {
                    if (const auto s = t->find("mipmap_strategy"); s != t->end() && s->is_string()) strategy = parseMipmapStrategy(s->get<std::string>());
                    if (const auto b = t->find("alpha_cutoff_bias"); b != t->end() && b->is_number()) alphaBias = b->get<float>();
                }
            }
        }
    }
    // A picture that is a strip of frames plays them (water, lava, fire ...): every frame is made ready with its mip levels, animate() swaps them in.
    if (!missing && !strip.empty() && strip.height >= strip.width * 2) {
        Animation& anim = made.animation;
        const int frameCount = strip.height / strip.width;
        for (int f = 0; f < frameCount; ++f) {
            Image frame;
            frame.width = frame.height = strip.width;
            const std::size_t bytes = static_cast<std::size_t>(strip.width) * static_cast<std::size_t>(strip.width) * 4;
            frame.rgba.assign(strip.rgba.begin() + static_cast<std::ptrdiff_t>(bytes * static_cast<std::size_t>(f)), strip.rgba.begin() + static_cast<std::ptrdiff_t>(bytes * static_cast<std::size_t>(f + 1)));
            anim.frames.push_back(generateMipLevels(resizeNearest(frame, size), kMipLevels, strategy, alphaBias));
        }
        const int defaultTime = std::max(1, animation.is_object() ? animation.value("frametime", 1) : 1);
        if (animation.is_object() && animation.contains("frames") && animation["frames"].is_array()) {
            for (const json& entry : animation["frames"]) {
                const int index = entry.is_number_integer() ? entry.get<int>() : entry.is_object() ? entry.value("index", 0) : 0;
                if (index < 0 || index >= frameCount) continue;
                anim.order.push_back(index);
                anim.ticks.push_back(std::max(1, entry.is_object() ? entry.value("time", defaultTime) : defaultTime));
            }
        }
        if (anim.order.empty()) {
            for (int f = 0; f < frameCount; ++f) {
                anim.order.push_back(f);
                anim.ticks.push_back(defaultTime);
            }
        }
        for (const int t : anim.ticks) anim.total += t;
    }
    made.mips = generateMipLevels(std::move(tile), kMipLevels, strategy, alphaBias);
    return made;
}

std::uint16_t BlockModels::putLayer(const std::string& name, Layer made, int replace) const {
    const auto layer = static_cast<std::uint16_t>(replace >= 0 ? static_cast<std::size_t>(replace) : layerMips_.size());
    std::erase_if(animations_, [layer](const Animation& a) { return a.layer == layer; });
    if (!made.animation.frames.empty()) {
        made.animation.layer = layer;
        animations_.push_back(std::move(made.animation));
    }
    std::vector<Image>& mips = made.mips;
    std::array<std::uint32_t, 4> sum{};  // (what it looks like far off: the average of what is there of the smallest level)
    for (std::size_t i = 0; i + 3 < mips.back().rgba.size(); i += 4) {
        const std::uint32_t a = mips.back().rgba[i + 3];
        for (std::size_t c = 0; c < 3; ++c) sum[c] += mips.back().rgba[i + c] * a;
        sum[3] += a;
    }
    if (sum[3] != 0 && layer < plain_.size()) plain_[layer].store(sum[0] / sum[3] << 16 | sum[1] / sum[3] << 8 | sum[2] / sum[3], std::memory_order_relaxed);
    if (replace >= 0) {
        layerTypes_[layer] = made.kind;
        layerMips_[layer] = std::move(mips);
        pendingFlag_.store(true, std::memory_order_release);
        return layer;
    }
    layerTypes_.push_back(made.kind);
    layerMips_.push_back(std::move(mips));
    layerOf_[name] = layer;
    pendingFlag_.store(true, std::memory_order_release);
    return layer;
}

bool BlockModels::reload(const ResourceManager& next) {
    const std::lock_guard<std::mutex> bakeLock(bakeMutex_);
    const std::lock_guard<std::mutex> lock(textureMutex_);
    const ResourceManager before(resources_);
    resources_.setPacks(next.packs());
    ++picturesChanged_;
    const auto moved = [&](const ResourceLocation& file) { return before.providers(file) != resources_.providers(file); };
    bool changed = false;
    // A pack of larger pictures: the tiles grow with it (not with FALCON_LOW_MEM, where they are scaled down to the size there is).
    if (const auto stone = locationOf("block/stone", "textures/", ".png"); moved(stone) && std::getenv("FALCON_LOW_MEM") == nullptr) {
        const auto file = resources_.readBytes(stone);
        const auto image = file ? decodePng(*file) : std::nullopt;
        if (image && image->width > 0 && image->width <= 512 && image->width != tile_) {
            tile_ = image->width;
            layerMips_[0] = generateMipLevels(missingTile(tile_), kMipLevels, MipmapStrategy::Mean);
            arrayCapacity_ = 0;  // (a new array, every layer sent again)
            changed = true;
        }
    }
    const bool all = changed;
    try {  // (no memory for the lists of what changed: all of it has, then)
    // The biomes' colour maps: kept from the start (or read again when asked for, FALCON_LOW_MEM), so a pack's were never seen.
    bool colours = false;
    for (const char* map : {"grass", "foliage", "dry_foliage"}) colours = colours || moved(locationOf(map, "textures/colormap/", ".png"));
    if (colours) {
        if (!mapsDropped_) grassMap_ = colorMap(resources_, "grass"), foliageMap_ = colorMap(resources_, "foliage"), dryFoliageMap_ = colorMap(resources_, "dry_foliage");
        plainsGrass_ = grassColor(0.8, 0.4);
        plainsFoliage_ = foliageColor(0.8, 0.4);
        changed = true;  // (the chunks are built again; the session gives the biomes their colours anew)
    }
    for (const auto& [name, layer] : layerOf_) {
        const std::string file = name.substr(0, name.find_first_of("@#"));
        if (layer == 0 || (!all && (pictures_.count(file) != 0 || (!moved(locationOf(file, "textures/", ".png")) && !moved(locationOf(file, "textures/", ".png.mcmeta")))))) continue;
        if (cardReader_) {  // (its 600 pictures one by one behind the game, which stood still for seconds; what is baked before one is there reads it itself)
            soon_.insert(name);
            changed = true;  // (it may be of another kind: the chunks are built again)
            continue;
        }
        const RenderType was = layerTypes_[layer];
        (void)makeLayer(name, layer);
        changed = changed || layerTypes_[layer] != was;
        if (layer < uploaded_) replaced_.push_back(layer);
    }
    for (const auto& [name, spec] : blockStates_) changed = changed || moved(locationOf(name, "blockstates/", ".json"));
    for (const auto& [name, raw] : rawModels_) changed = changed || moved(locationOf(name, "models/", ".json"));
    {
        const std::lock_guard<std::mutex> sizes(blockTextureSizeMutex_);
        blockTextureSizes_.clear();
    }
    entityTextureSizes_.clear();
    if (!changed) return false;
    if (cardReader_ && !soon_.empty()) readSoon();
    } catch (const std::bad_alloc&) {
        changed = true;
    }
    // A chunk may be being built from what was baked before: that goes at the next change of packs, long after.
    for (std::size_t i = 0; i < registry_.stateCount(); ++i) slots_[i].store(nullptr);
    retired_ = std::move(owned_);
    owned_.clear();
    blockStates_.clear();
    rawModels_.clear();
    bakedModels_.clear();
    return true;
}

RenderType BlockModels::layerType(std::uint16_t layer) const {
    std::lock_guard<std::mutex> lock(textureMutex_);
    return layer < layerTypes_.size() ? layerTypes_[layer] : RenderType::Opaque;
}

Image BlockModels::layerImage(std::uint16_t layer) const {
    std::lock_guard<std::mutex> lock(textureMutex_);
    return layer < layerMips_.size() ? layerMips_[layer][0] : missingTile(tile_);
}

std::size_t BlockModels::layerCount() const {
    std::lock_guard<std::mutex> lock(textureMutex_);
    return layerMips_.size();
}

// FALCON_LOW_MEM: a worker holds the lock while it reads a picture off the card and decodes it, and the frame waited for that (16 to 22 ms on
// the Wii). There the pictures go up a frame later instead; what is drawn with one that is not there yet is left out until it is (gx_gl).
static std::unique_lock<std::mutex> lockUnlessBusy(std::mutex& mutex) {
    static const bool lowMemory = std::getenv("FALCON_LOW_MEM") != nullptr;
    return lowMemory ? std::unique_lock<std::mutex>(mutex, std::try_to_lock) : std::unique_lock<std::mutex>(mutex);
}

void BlockModels::uploadPending() {
    if (!pendingFlag_.load(std::memory_order_acquire)) return;
    const auto lock = lockUnlessBusy(textureMutex_);
    if (!lock.owns_lock()) return;
    if (static_cast<int>(layerMips_.size()) > arrayCapacity_) {
        int capacity = std::max(256, arrayCapacity_);
        while (capacity < static_cast<int>(layerMips_.size())) capacity *= 2;
        array_ = TextureArray2D(tile_, capacity);
        array_.setMaxLevel(mipmapLevels_);
        array_.setAnisotropy(anisotropy_);
        arrayCapacity_ = capacity;
        uploaded_ = 0;
    }
    for (std::size_t i = uploaded_; i < layerMips_.size(); ++i) {
        array_.setLayer(static_cast<int>(i), layerMips_[i][0]);
        array_.setLayerMips(static_cast<int>(i), layerMips_[i]);  // (the game's mip levels, not the GPU's box filter)
    }
    for (const std::uint16_t i : replaced_) array_.setLayer(i, layerMips_[i][0]), array_.setLayerMips(i, layerMips_[i]);
    replaced_.clear();
    uploaded_ = layerMips_.size();
    pendingFlag_.store(false, std::memory_order_release);
}

void BlockModels::animate(double ticks) {
    // (they change with the ticks: a frame between two has nothing to do once all of them have had their turn)
    const auto tick = static_cast<std::uint64_t>(ticks);
    if (tick == animatedTick_ && animationsLeft_ == 0) return;
    const auto lock = lockUnlessBusy(textureMutex_);
    if (!lock.owns_lock()) return;
    // (FALCON_LOW_MEM: two a frame, in turn. Most change at once, every second or third tick: 1.7 ms of a 3DS's frame.)
    static const std::size_t most = std::getenv("FALCON_LOW_MEM") != nullptr ? 2 : animations_.max_size();
    std::size_t changed = 0;
    if (tick != animatedTick_) animatedTick_ = tick, animationsLeft_ = animations_.size();
    for (; animationsLeft_ > 0 && changed < most; --animationsLeft_) {
        if (animations_.empty()) break;
        nextAnimation_ = (nextAnimation_ + 1) % animations_.size();
        Animation& a = animations_[nextAnimation_];
        if (static_cast<std::size_t>(a.layer) >= uploaded_ || a.total <= 0) continue;
        int t = static_cast<int>(tick % static_cast<std::uint64_t>(a.total));
        std::size_t shown = 0;
        for (; shown + 1 < a.order.size() && t >= a.ticks[shown]; ++shown) t -= a.ticks[shown];
        if (static_cast<int>(shown) == a.shown) continue;
        a.shown = static_cast<int>(shown);
        ++changed;
        const std::vector<Image>& frame = a.frames[static_cast<std::size_t>(a.order[shown])];
        array_.setLayer(a.layer, frame[0]);
        array_.setLayerMips(a.layer, frame);
    }
}

void BlockModels::bindTextures(unsigned unit) const { array_.bind(unit); }

void BlockModels::setAnisotropy(int samples) {
    if (samples == anisotropy_) return;
    anisotropy_ = samples;
    array_.setAnisotropy(samples);
}

void BlockModels::setMipmapLevels(int levels) {
    if (levels == mipmapLevels_) return;
    mipmapLevels_ = levels;
    array_.setMaxLevel(levels);
}

// ---------------------------------------------------------------------------------------------------------------
// Tints

std::uint32_t BlockModels::grassColor(double temperature, double downfall) const {
    if (mapsDropped_) return climateColor(colorMap(resources_, "grass"), temperature, downfall, 0x91BD59);
    return climateColor(grassMap_, temperature, downfall, 0x91BD59);
}

std::uint32_t BlockModels::foliageColor(double temperature, double downfall) const {
    if (mapsDropped_) return climateColor(colorMap(resources_, "foliage"), temperature, downfall, 0x77AB2F);
    return climateColor(foliageMap_, temperature, downfall, 0x77AB2F);
}

std::uint32_t BlockModels::tintColor(const StateRender& state, int, int, int) const {
    switch (static_cast<TintSource>(state.tintSource)) {
        case TintSource::Grass: return plainsGrass_;
        case TintSource::Foliage: return plainsFoliage_;
        case TintSource::DryFoliage: return dryFoliage_;
        case TintSource::Water: return 0x3F76E4;
        case TintSource::Constant: return state.tintConstant;
        case TintSource::None: break;
    }
    return 0xFFFFFF;
}

// ---------------------------------------------------------------------------------------------------------------
// Models

std::shared_ptr<const BlockModels::RawModel> BlockModels::loadModel(const std::string& name) const {
    if (const auto it = rawModels_.find(name); it != rawModels_.end()) return it->second;
    rawModels_[name] = nullptr;  // also stops a parent cycle
    const auto text = resources_.readText(locationOf(name, "models/", ".json"));
    if (!text) return nullptr;
    const json doc = json::parse(*text, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return nullptr;
    auto raw = std::make_shared<RawModel>();
    if (const auto parent = doc.find("parent"); parent != doc.end() && parent->is_string()) {
        const std::string p = stripNamespace(parent->get<std::string>());
        if (p.rfind("builtin/", 0) != 0) {
            if (const auto base = loadModel(p)) {
                raw->textures = base->textures;
                raw->elements = base->elements;
                raw->display = base->display;
                raw->generated = base->generated;
                raw->builtinEntity = base->builtinEntity;
                raw->guiLight = base->guiLight;
                raw->ambientOcclusion = base->ambientOcclusion;
            }
        } else if (p == "builtin/generated") {
            raw->generated = true;
        } else if (p == "builtin/entity") {
            raw->builtinEntity = true;
        }
    }
    if (const auto light = doc.find("gui_light"); light != doc.end() && light->is_string()) raw->guiLight = light->get<std::string>();
    if (const auto ao = doc.find("ambientocclusion"); ao != doc.end() && ao->is_boolean()) raw->ambientOcclusion = ao->get<bool>();
    if (const auto display = doc.find("display"); display != doc.end() && display->is_object()) {
        for (auto it = display->begin(); it != display->end(); ++it) {
            if (!it.value().is_object()) continue;
            DisplayTransform t;
            t.present = true;
            const auto read = [&](const char* key, std::array<float, 3>& out) {
                const auto v = it.value().find(key);
                if (v == it.value().end() || !v->is_array() || v->size() != 3) return;
                for (std::size_t i = 0; i < 3; ++i) out[i] = (*v)[i].is_number() ? (*v)[i].get<float>() : out[i];
            };
            read("rotation", t.rotation);
            read("translation", t.translation);
            read("scale", t.scale);
            for (float& v : t.translation) v = std::clamp(v, -80.0f, 80.0f);  // ItemTransform clamps to +-5 blocks
            for (float& v : t.scale) v = std::min(v, 4.0f);
            raw->display[it.key()] = t;
        }
    }
    if (const auto textures = doc.find("textures"); textures != doc.end() && textures->is_object()) {
        for (auto it = textures->begin(); it != textures->end(); ++it) {
            const json& tv = it.value();
            if (tv.is_string()) {
                raw->textures[it.key()] = tv.get<std::string>();
            } else if (tv.is_object() && tv.contains("sprite") && tv["sprite"].is_string()) {
                raw->textures[it.key()] = (tv.value("force_translucent", false) ? "~" : "") + tv["sprite"].get<std::string>();  // "~": drawn see-through
            }
        }
    }
    if (const auto elements = doc.find("elements"); elements != doc.end() && elements->is_array()) {
        raw->elements = std::make_shared<json>(*elements);
    }
    rawModels_[name] = raw;
    return raw;
}

QuadList BlockModels::bakeModel(const std::string& rawName, int xRot, int yRot, bool uvlock) const {
    const std::string name = stripNamespace(rawName);
    const std::string key = name + "|" + std::to_string(xRot) + "|" + std::to_string(yRot) + (uvlock ? "|L" : "");
    if (const auto it = bakedModels_.find(key); it != bakedModels_.end()) return it->second;
    auto quads = std::make_shared<std::vector<ModelQuad>>();
    const auto model = loadModel(name);
    if (model && model->elements) {
        const auto resolve = [&](std::string ref) -> std::string {
            for (int guard = 0; guard < 16 && !ref.empty() && ref[0] == '#'; ++guard) {
                const auto it = model->textures.find(ref.substr(1));
                if (it == model->textures.end()) return "missingno";
                ref = it->second;
            }
            return ref.empty() || ref[0] == '#' ? "missingno" : ref;
        };
        const auto readVec = [](const json& j, Vec3& out) {
            if (!j.is_array() || j.size() != 3) return false;
            for (std::size_t i = 0; i < 3; ++i) out[i] = j[i].get<double>();
            return true;
        };
        for (const json& element : *model->elements) {
            Vec3 from{}, to{};
            if (!element.is_object() || !readVec(element.value("from", json()), from) || !readVec(element.value("to", json()), to)) continue;
            const bool shade = element.value("shade", true);
            const int shadeOverride = element.contains("shade_direction_override") && element["shade_direction_override"].is_string()
                                          ? faceFromName(element["shade_direction_override"].get<std::string>())
                                          : -1;
            bool rotated = false;
            Vec3 origin{8, 8, 8};
            int axis = 1;
            double angle = 0;
            bool rescale = false;
            if (const auto rot = element.find("rotation"); rot != element.end() && rot->is_object()) {
                readVec(rot->value("origin", json()), origin);
                const std::string a = rot->value("axis", std::string("y"));
                axis = a == "x" ? 0 : a == "z" ? 2 : 1;
                angle = rot->value("angle", 0.0);
                rescale = rot->value("rescale", false);
                rotated = angle != 0.0;
            }
            const auto faces = element.find("faces");
            if (faces == element.end() || !faces->is_object()) continue;
            for (auto fi = faces->begin(); fi != faces->end(); ++fi) {
                const int dir = faceFromName(fi.key());
                const json& f = fi.value();
                if (dir < 0 || !f.is_object()) continue;
                ModelQuad quad;
                std::string texture = f.value("texture", std::string("#missing"));
                if (!texture.starts_with('#')) texture.insert(0, 1, '#');  // (a face always names one of the model's textures: the heavy core leaves the # out)
                texture = resolve(texture);
                const bool forceTranslucent = !texture.empty() && texture[0] == '~';
                if (forceTranslucent) texture.erase(0, 1);
                quad.layer = layerFor(texture);
                quad.type = forceTranslucent ? RenderType::Translucent : layerType(quad.layer);
                quad.tint = static_cast<std::int8_t>(f.value("tintindex", -1));
                quad.shade = shade;
                quad.ao = model->ambientOcclusion;
                if (shadeOverride >= 0) {
                    static constexpr Vec3 kNormals[kFaceCount] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                    Vec3 n = variantRotate({kNormals[shadeOverride][0] + 0.5, kNormals[shadeOverride][1] + 0.5, kNormals[shadeOverride][2] + 0.5}, xRot, yRot);
                    for (double& v : n) v -= 0.5;
                    quad.shadeFace = static_cast<std::int8_t>(nearestFace(n));
                }
                // Where the picture is taken from (1/16 of the texture) and how it is turned.
                std::array<double, 4> uv = defaultUv(dir, from, to);
                if (const auto u = f.find("uv"); u != f.end() && u->is_array() && u->size() == 4) {
                    for (std::size_t i = 0; i < 4; ++i) uv[i] = (*u)[i].get<double>();
                }
                const int turn = ((f.value("rotation", 0) / 90) % 4 + 4) % 4;
                // The corner order of the game: vertex 0 takes (u0, v0), 1 (u0, v1), 2 (u1, v1), 3 (u1, v0); turning shifts it.
                const auto cornerU = [&](int i) { const int s = (i + turn) % 4; return s == 0 || s == 1 ? uv[0] : uv[2]; };
                const auto cornerV = [&](int i) { const int s = (i + turn) % 4; return s == 0 || s == 3 ? uv[1] : uv[3]; };
                for (int i = 0; i < 4; ++i) {
                    Vec3 p;
                    for (int a = 0; a < 3; ++a) {
                        const double lo = from[static_cast<std::size_t>(a)];
                        const double hi = to[static_cast<std::size_t>(a)];
                        p[static_cast<std::size_t>(a)] = (kCorners[dir].sel[i][a] ? hi : lo) / 16.0;
                    }
                    if (rotated) {
                        const Vec3 o{origin[0] / 16.0, origin[1] / 16.0, origin[2] / 16.0};
                        p = rotateAbout(p, o, axis, angle, rescale);
                    }
                    p = variantRotate(p, xRot, yRot);
                    for (int a = 0; a < 3; ++a) quad.pos[static_cast<std::size_t>(i)][static_cast<std::size_t>(a)] = static_cast<float>(p[static_cast<std::size_t>(a)]);
                    quad.uv[static_cast<std::size_t>(i)] = {static_cast<float>(cornerU(i) / 16.0), static_cast<float>(cornerV(i) / 16.0)};
                }
                // Which way it faces now: from its corners.
                const auto sub = [](const std::array<float, 3>& a, const std::array<float, 3>& b) { return Vec3{double(a[0] - b[0]), double(a[1] - b[1]), double(a[2] - b[2])}; };
                const Vec3 e1 = sub(quad.pos[1], quad.pos[0]);
                const Vec3 e2 = sub(quad.pos[2], quad.pos[0]);
                const Vec3 normal{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
                quad.face = static_cast<std::uint8_t>(nearestFace(normal));
                {
                    const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
                    const double along = std::max({std::abs(normal[0]), std::abs(normal[1]), std::abs(normal[2])});
                    quad.axial = length > 1e-12 && along / length > 0.99999;
                }
                if (uvlock && (xRot != 0 || yRot != 0)) {
                    for (int i = 0; i < 4; ++i) {
                        const Vec3 p{quad.pos[static_cast<std::size_t>(i)][0], quad.pos[static_cast<std::size_t>(i)][1], quad.pos[static_cast<std::size_t>(i)][2]};
                        double u = 0, v = 0;
                        lockedUv(quad.face, p, u, v);
                        quad.uv[static_cast<std::size_t>(i)] = {static_cast<float>(u / 16.0), static_cast<float>(v / 16.0)};
                    }
                }
                if (const auto cull = f.find("cullface"); cull != f.end() && cull->is_string()) {
                    const int c = faceFromName(cull->get<std::string>());
                    if (c >= 0) {
                        static constexpr Vec3 kNormals[kFaceCount] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                        Vec3 n = variantRotate({kNormals[c][0] + 0.5, kNormals[c][1] + 0.5, kNormals[c][2] + 0.5}, xRot, yRot);
                        for (double& v : n) v -= 0.5;
                        quad.cullFace = static_cast<std::int8_t>(nearestFace(n));
                    }
                }
                // A picture wider than a tile (a 26.3 sign's 32 x 32) would lose every other texel shrunk into one layer: the face is cut
                // into tile-sized pieces of its region instead, each its own layer (as entity faces are), corners found bilinearly.
                const std::string plain = stripNamespace(texture);
                const std::pair<int, int> size = plain.find_first_of("@#") == std::string::npos ? blockTextureSize(plain) : std::pair<int, int>{-1, -1};
                if (size.first > tile_ && size.second > 0 && size.second <= size.first) {
                    float u0 = quad.uv[0][0], u1 = u0, v0 = quad.uv[0][1], v1 = v0;
                    for (const auto& c : quad.uv) u0 = std::min(u0, c[0]), u1 = std::max(u1, c[0]), v0 = std::min(v0, c[1]), v1 = std::max(v1, c[1]);
                    const int rx0 = static_cast<int>(std::lround(u0 * size.first)), ry0 = static_cast<int>(std::lround(v0 * size.second));
                    const int rw = static_cast<int>(std::lround(u1 * size.first)) - rx0, rh = static_cast<int>(std::lround(v1 * size.second)) - ry0;
                    if (rw > 0 && rh > 0) {
                        std::array<std::array<int, 2>, 4> corner{};  // (each corner: at the high u, at the high v)
                        std::array<std::array<float, 3>, 4> byCorner{};
                        for (std::size_t k = 0; k < 4; ++k) {
                            corner[k] = {quad.uv[k][0] > (u0 + u1) * 0.5f ? 1 : 0, quad.uv[k][1] > (v0 + v1) * 0.5f ? 1 : 0};
                            byCorner[static_cast<std::size_t>(corner[k][0] + 2 * corner[k][1])] = quad.pos[k];
                        }
                        const int nx = (rw + tile_ - 1) / tile_, ny = (rh + tile_ - 1) / tile_;
                        for (int j = 0; j < ny; ++j) {
                            for (int i = 0; i < nx; ++i) {
                                const int cx0 = i * rw / nx, cx1 = (i + 1) * rw / nx, cy0 = j * rh / ny, cy1 = (j + 1) * rh / ny;
                                if (cx1 <= cx0 || cy1 <= cy0) continue;
                                ModelQuad piece = quad;
                                piece.layer = layerFor(plain + "@" + std::to_string(rx0 + cx0) + "," + std::to_string(ry0 + cy0) + "," + std::to_string(cx1 - cx0) + "," + std::to_string(cy1 - cy0));
                                if (!forceTranslucent) piece.type = layerType(piece.layer);
                                for (std::size_t k = 0; k < 4; ++k) {
                                    const double s = static_cast<double>(corner[k][0] ? cx1 : cx0) / rw, t = static_cast<double>(corner[k][1] ? cy1 : cy0) / rh;
                                    for (std::size_t a = 0; a < 3; ++a) {
                                        const double top = byCorner[0][a] + (byCorner[1][a] - byCorner[0][a]) * s, bottom = byCorner[2][a] + (byCorner[3][a] - byCorner[2][a]) * s;
                                        piece.pos[k][a] = static_cast<float>(top + (bottom - top) * t);
                                    }
                                    piece.uv[k] = {static_cast<float>(corner[k][0] ? (cx1 - cx0) : 0) / static_cast<float>(tile_),
                                                   static_cast<float>(corner[k][1] ? (cy1 - cy0) : 0) / static_cast<float>(tile_)};
                                }
                                quads->push_back(piece);
                            }
                        }
                        continue;
                    }
                }
                quads->push_back(quad);
            }
        }
    }
    bakedModels_[key] = quads;
    return quads;
}

namespace {
using Mat34 = std::array<double, 12>;  // 3 x 4, row major: a pose stack's matrix
Mat34 mat34Mul(const Mat34& a, const Mat34& b) {
    Mat34 r{};
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j) {
            double v = j == 3 ? a[static_cast<std::size_t>(i * 4 + 3)] : 0.0;
            for (int k = 0; k < 3; ++k) v += a[static_cast<std::size_t>(i * 4 + k)] * b[static_cast<std::size_t>(k * 4 + j)];
            r[static_cast<std::size_t>(i * 4 + j)] = v;
        }
    }
    return r;
}
Mat34 mat34Translate(double x, double y, double z) { return {1, 0, 0, x, 0, 1, 0, y, 0, 0, 1, z}; }
Mat34 mat34Scale(double x, double y, double z) { return {x, 0, 0, 0, 0, y, 0, 0, 0, 0, z, 0}; }
Mat34 mat34RotX(double a) { return {1, 0, 0, 0, 0, std::cos(a), -std::sin(a), 0, 0, std::sin(a), std::cos(a), 0}; }
Mat34 mat34RotY(double a) { return {std::cos(a), 0, std::sin(a), 0, 0, 1, 0, 0, -std::sin(a), 0, std::cos(a), 0}; }
Mat34 mat34RotZ(double a) { return {std::cos(a), -std::sin(a), 0, 0, std::sin(a), std::cos(a), 0, 0, 0, 0, 1, 0}; }
constexpr double kPiD = 3.14159265358979323846;
}  // namespace

std::pair<int, int> BlockModels::blockTextureSize(const std::string& texture) const {
    std::lock_guard<std::mutex> lock(blockTextureSizeMutex_);
    auto& size = blockTextureSizes_[texture];
    if (size.first == 0) {
        size = {-1, -1};
        if (const auto bytes = resources_.readBytes(locationOf(texture, "textures/", ".png")); bytes && bytes->size() >= 24) {  // (IHDR: width, height)
            const auto be = [&](std::size_t at) { return (int((*bytes)[at]) << 24) | (int((*bytes)[at + 1]) << 16) | (int((*bytes)[at + 2]) << 8) | int((*bytes)[at + 3]); };
            size = {be(16), be(20)};
        }
    }
    return size;
}

std::pair<int, int> BlockModels::entityTextureSize(const std::string& texture) const {
    auto& size = entityTextureSizes_[texture];
    if (size.first == 0) {
        size = {-1, -1};
        {
            std::lock_guard<std::mutex> lock(textureMutex_);
            if (const auto own = pictures_.find(texture); own != pictures_.end()) return size = {own->second.image.width, own->second.image.width};  // (a skin, of which only the head's rows are kept)
        }
        if (const auto bytes = resources_.readBytes(locationOf(texture, "textures/", ".png"))) {
            if (const auto image = decodePng(*bytes); image && !image->empty()) size = {image->width, image->height};
        }
    }
    return size;
}

const EntityPart* BlockModels::entityModel(const std::string& modelKey) const {
    if (const auto it = entityModels_.find(modelKey); it != entityModels_.end()) return it->second ? &*it->second : nullptr;
    std::string error;
    std::optional<EntityPart> model = resources_.dataRoot().empty() ? std::nullopt : loadEntityModel(resources_.dataRoot(), modelKey, error);
    if (!model) falcon::log::line("block entity model %s: %s\n", modelKey.c_str(), error.empty() ? "no data folder" : error.c_str());
    auto& slot = entityModels_[modelKey];
    slot = std::move(model);
    return slot ? &*slot : nullptr;
}

// ModelPart.translateAndRotate down the tree: offset (1/16 block), rotation Z then Y then X, scale; `adjust` may move or turn a part (and change its
// picture) first, as a renderer's setupAnim does.
void BlockModels::appendEntityQuads(const EntityPart& part, const std::string& texture, const std::array<double, 12>& parent, const PartAdjust* adjust,
                                    std::vector<ModelQuad>& out) const {
    PartPose pose{part.offset, part.rotation, texture};
    if (adjust != nullptr) (*adjust)(part.name, pose);
    const std::pair<int, int> size = entityTextureSize(pose.texture);
    if (size.first <= 0) return;
    const double cx = std::cos(pose.rotation[0]), sx = std::sin(pose.rotation[0]), cyy = std::cos(pose.rotation[1]), syy = std::sin(pose.rotation[1]),
                 cz = std::cos(pose.rotation[2]), sz = std::sin(pose.rotation[2]);
    const Mat34 rz{cz, -sz, 0, 0, sz, cz, 0, 0, 0, 0, 1, 0}, ry{cyy, 0, syy, 0, 0, 1, 0, 0, -syy, 0, cyy, 0}, rx{1, 0, 0, 0, 0, cx, -sx, 0, 0, sx, cx, 0};
    Mat34 local = mat34Mul(mat34Mul(rz, ry), rx);
    for (int i = 0; i < 3; ++i) {
        for (int k = 0; k < 3; ++k) local[static_cast<std::size_t>(i * 4 + k)] *= part.scale[static_cast<std::size_t>(k)];
        local[static_cast<std::size_t>(i * 4 + 3)] = pose.offset[static_cast<std::size_t>(i)];
    }
    const Mat34 m = mat34Mul(parent, local);
    for (const EntityPolygon& poly : part.polygons) {
        double u0 = 1e9, v0 = 1e9, u1 = -1e9, v1 = -1e9;
        for (const auto& v : poly.vertex) {
            u0 = std::min(u0, static_cast<double>(v[3])), u1 = std::max(u1, static_cast<double>(v[3]));
            v0 = std::min(v0, static_cast<double>(v[4])), v1 = std::max(v1, static_cast<double>(v[4]));
        }
        const int rx0 = static_cast<int>(std::lround(u0 * size.first)), ry0 = static_cast<int>(std::lround(v0 * size.second));
        const int rw = static_cast<int>(std::lround(u1 * size.first)) - rx0, rh = static_cast<int>(std::lround(v1 * size.second)) - ry0;
        if (rw <= 0 || rh <= 0) continue;
        // The face's corners in the model's space, and where each vertex sits on the face's picture (0 or 1 across and down).
        std::array<std::array<double, 3>, 4> at{};
        std::array<std::array<int, 2>, 4> corner{};
        std::array<std::array<double, 3>, 4> byCorner{};  // [s + 2 t]
        for (std::size_t i = 0; i < 4; ++i) {
            const auto& v = poly.vertex[i];
            for (int r = 0; r < 3; ++r) {
                at[i][static_cast<std::size_t>(r)] = m[static_cast<std::size_t>(r * 4)] * v[0] + m[static_cast<std::size_t>(r * 4 + 1)] * v[1] + m[static_cast<std::size_t>(r * 4 + 2)] * v[2] +
                                                     m[static_cast<std::size_t>(r * 4 + 3)];
            }
            corner[i] = {v[3] * size.first - rx0 > rw * 0.5 ? 1 : 0, v[4] * size.second - ry0 > rh * 0.5 ? 1 : 0};
            byCorner[static_cast<std::size_t>(corner[i][0] + 2 * corner[i][1])] = at[i];
        }
        const auto lerpAt = [&](double s, double t) {
            std::array<float, 3> p{};
            for (std::size_t r = 0; r < 3; ++r) {
                const double top = byCorner[0][r] + (byCorner[1][r] - byCorner[0][r]) * s, bottom = byCorner[2][r] + (byCorner[3][r] - byCorner[2][r]) * s;
                p[r] = static_cast<float>(top + (bottom - top) * t);
            }
            return p;
        };
        // A face bigger than a tile is cut into tile-sized pieces, each its own layer, so every texel is drawn as it is (a shield's 12 x 22
        // front, a banner's flag) instead of shrunk.
        const int nx = (rw + tile_ - 1) / tile_, ny = (rh + tile_ - 1) / tile_;
        for (int j = 0; j < ny; ++j) {
            for (int i = 0; i < nx; ++i) {
                const int cx0 = i * rw / nx, cx1 = (i + 1) * rw / nx, cy0 = j * rh / ny, cy1 = (j + 1) * rh / ny;
                const int pw = cx1 - cx0, ph = cy1 - cy0;
                if (pw <= 0 || ph <= 0) continue;
                const double s = std::min(1.0, static_cast<double>(tile_) / std::max(pw, ph));
                const double tw = std::max(1L, std::lround(pw * s)) / static_cast<double>(tile_), th = std::max(1L, std::lround(ph * s)) / static_cast<double>(tile_);
                ModelQuad quad;
                // A skin's head: its twelve faces are quarters of the skin's first four 16 x 16 squares, so those are its layers (not one for each face).
                const bool quarter = pose.texture.starts_with("skin/") && pw <= 16 && ph <= 16;
                const int qx = quarter ? (rx0 + cx0) % 16 : 0, qy = quarter ? (ry0 + cy0) % 16 : 0;
                quad.layer = layerFor(pose.texture + "@" + std::to_string(rx0 + cx0 - qx) + "," + std::to_string(ry0 + cy0 - qy) + "," + std::to_string(quarter ? 16 : pw) + "," + std::to_string(quarter ? 16 : ph));
                quad.type = layerType(quad.layer);
                quad.tint = -1;
                quad.shade = true;
                quad.ao = false;  // (an entity is lit by its block's light, not shaded at the corners)
                for (std::size_t k = 0; k < 4; ++k) {
                    const int cs = corner[k][0], ct = corner[k][1];
                    const double sx = static_cast<double>(cs ? cx1 : cx0) / rw, ty = static_cast<double>(ct ? cy1 : cy0) / rh;
                    quad.pos[k] = lerpAt(sx, ty);
                    quad.uv[k] = {static_cast<float>(cs ? tw : 0.0), static_cast<float>(ct ? th : 0.0)};
                    if (quarter) {  // (a hair inside: past its edge is the next face)
                        const double in = 1.0 / 1024.0;
                        quad.uv[k] = {static_cast<float>(static_cast<double>(qx) / tile_ + (cs ? tw - in : in)), static_cast<float>(static_cast<double>(qy) / tile_ + (ct ? th - in : in))};
                    }
                }
                const auto sub = [](const std::array<float, 3>& a, const std::array<float, 3>& b) { return Vec3{double(a[0] - b[0]), double(a[1] - b[1]), double(a[2] - b[2])}; };
                const Vec3 e1 = sub(quad.pos[1], quad.pos[0]), e2 = sub(quad.pos[2], quad.pos[0]);
                const Vec3 normal{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
                quad.face = static_cast<std::uint8_t>(nearestFace(normal));
                const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
                quad.axial = length > 1e-12 && std::max({std::abs(normal[0]), std::abs(normal[1]), std::abs(normal[2])}) / length > 0.99999;
                out.push_back(quad);
            }
        }
    }
    for (const EntityPart& child : part.children) appendEntityQuads(child, pose.texture, m, adjust, out);
}

QuadList BlockModels::entityQuads(const std::string& modelKey, const std::string& texture, const std::array<double, 12>& post) const {
    std::string key = "entity|" + modelKey + "|" + texture;
    for (const double v : post) key += "|" + std::to_string(std::lround(v * 10000.0));
    if (const auto it = bakedModels_.find(key); it != bakedModels_.end()) return it->second;
    QuadList result;
    const EntityPart* model = entityTextureSize(texture).first > 0 ? entityModel(modelKey) : nullptr;
    if (model) {
        auto quads = std::make_shared<std::vector<ModelQuad>>();
        appendEntityQuads(*model, texture, mat34Mul(post, mat34Scale(1.0 / 16.0, 1.0 / 16.0, 1.0 / 16.0)), nullptr, *quads);
        result = quads;
    } else {
        falcon::log::line("block entity model %s: no picture %s\n", modelKey.c_str(), texture.c_str());
    }
    bakedModels_[key] = result;
    return result;
}

BlockModels::SubRect BlockModels::subRect(const std::string& texture, int rx, int ry, int rw, int rh) const {
    SubRect r;
    if (rw <= 0 || rh <= 0) return r;
    const double s = std::min(1.0, static_cast<double>(tile_) / std::max(rw, rh));
    r.layer = layerFor(texture + "@" + std::to_string(rx) + "," + std::to_string(ry) + "," + std::to_string(rw) + "," + std::to_string(rh));
    r.tw = static_cast<float>(std::max(1L, std::lround(rw * s))) / static_cast<float>(tile_);
    r.th = static_cast<float>(std::max(1L, std::lround(rh * s))) / static_cast<float>(tile_);
    r.type = layerType(r.layer);
    return r;
}

bool BlockModels::bannerFlagPivot(Block block, std::array<double, 3>& pivot, std::array<double, 3>& axis) const {
    const std::string& n = registry_.type(block).name;
    if (!n.ends_with("_banner")) return false;
    const bool wall = n.find("_wall_banner") != std::string::npos;
    const std::string_view f = registry_.get(block, "facing");
    const double facingYRot = f == "west" ? 90.0 : f == "north" ? 180.0 : f == "east" ? 270.0 : 0.0;
    const double degrees = wall ? -facingYRot : -22.5 * std::atoi(std::string(registry_.get(block, "rotation")).c_str());
    const Mat34 m = mat34Mul(mat34Mul(mat34Translate(0.5, 0.0, 0.5), mat34RotY(degrees * kPiD / 180.0)), mat34Scale(2.0 / 3.0, -2.0 / 3.0, -2.0 / 3.0));
    const double py = (wall ? -20.5 : -44.0) / 16.0, pz = (wall ? 10.5 : 0.0) / 16.0;  // (the flag part's offset in the entity model)
    for (int r = 0; r < 3; ++r) {
        pivot[static_cast<std::size_t>(r)] = m[static_cast<std::size_t>(r * 4 + 1)] * py + m[static_cast<std::size_t>(r * 4 + 2)] * pz + m[static_cast<std::size_t>(r * 4 + 3)];
        axis[static_cast<std::size_t>(r)] = m[static_cast<std::size_t>(r * 4)] * 1.5;  // (the model's x axis, scale taken off)
    }
    return true;
}

std::vector<ExtraQuad> BlockModels::bannerPatternQuads(Block block, const std::vector<std::pair<std::string, std::uint32_t>>& layers) const {
    std::vector<ExtraQuad> out;
    const std::string& n = registry_.type(block).name;
    if (!n.ends_with("_banner") || layers.empty()) return out;
    const bool wall = n.find("_wall_banner") != std::string::npos;
    const std::string_view f = registry_.get(block, "facing");
    const double facingYRot = f == "west" ? 90.0 : f == "north" ? 180.0 : f == "east" ? 270.0 : 0.0;
    const double degrees = wall ? -facingYRot : -22.5 * std::atoi(std::string(registry_.get(block, "rotation")).c_str());
    const Mat34 placed = mat34Mul(mat34Mul(mat34Translate(0.5, 0.0, 0.5), mat34RotY(degrees * kPiD / 180.0)), mat34Scale(2.0 / 3.0, -2.0 / 3.0, -2.0 / 3.0));
    const std::string kind = wall ? "minecraft:wall_banner" : "minecraft:standing_banner";
    int index = 0;
    for (const auto& [asset, rgb] : layers) {
        ++index;
        QuadList flag = entityQuads(kind + "#flag", "entity/banner/" + asset, placed);
        if (!flag) continue;
        for (const ModelQuad& q : *flag) {  // (each layer a hair further out than the last, so none fights the one under it for the pixels)
            const auto sub = [](const std::array<float, 3>& a, const std::array<float, 3>& b) { return std::array<double, 3>{a[0] - b[0], a[1] - b[1], a[2] - b[2]}; };
            const auto e1 = sub(q.pos[1], q.pos[0]), e2 = sub(q.pos[2], q.pos[0]);
            std::array<double, 3> normal{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
            const double length = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
            if (length < 1e-12) continue;
            ExtraQuad e;
            e.quad = q;
            e.quad.type = RenderType::Cutout;
            for (auto& p : e.quad.pos) {
                for (int k = 0; k < 3; ++k) p[static_cast<std::size_t>(k)] += static_cast<float>(normal[static_cast<std::size_t>(k)] / length * 0.002 * index);
            }
            e.rgb = rgb;
            out.push_back(e);
        }
    }
    return out;
}

// A head's parts with its animation at 0 (SkullModelBase.setupAnim): the dragon's jaw a little open, the piglin's ears hanging out.
void BlockModels::headAtRest(const std::string& part, PartPose& p) {
    if (part == "jaw") p.rotation[0] = 0.2f;
    else if (part == "left_ear") p.rotation[2] = -0.7f;
    else if (part == "right_ear") p.rotation[2] = 0.7f;
}

std::vector<ExtraQuad> BlockModels::specialItemQuads(const SpecialItem& item, const ItemStack* stack) const {
    std::vector<ExtraQuad> out;
    const std::string skin = item.type == "head" && stack != nullptr ? headPicture(*stack) : std::string();
    std::lock_guard<std::mutex> lock(bakeMutex_);
    const Mat34 at = mat34Mul(item.at, mat34Scale(1.0 / 16.0, 1.0 / 16.0, 1.0 / 16.0));
    const auto add = [&](const std::string& model, const std::string& texture, std::uint32_t rgb = 0xFFFFFF, const PartAdjust& adjust = {}) {
        const EntityPart* part = entityTextureSize(texture).first > 0 ? entityModel(model) : nullptr;
        if (part == nullptr) return;
        std::vector<ModelQuad> quads;
        appendEntityQuads(*part, texture, at, adjust ? &adjust : nullptr, quads);
        for (const ModelQuad& q : quads) out.push_back({q, rgb});
    };
    const std::string& t = item.type;
    if (t == "chest") {
        add("minecraft:chest#main", "entity/chest/" + (item.texture.empty() ? std::string("normal") : item.texture));
    } else if (t == "shulker_box") {
        add("minecraft:shulker_box#main", "entity/shulker/" + (item.texture.empty() ? std::string("shulker") : item.texture));
    } else if (t == "conduit") {
        add("minecraft:conduit#shell", "entity/conduit/base");
    } else if (t == "trident") {
        add("minecraft:trident#main", "entity/trident/trident");
    } else if (t == "copper_golem_statue") {  // CopperGolemStatueModel.setupAnim: the root upright
        std::string picture = item.texture;  // ("textures/entity/copper_golem/copper_golem.png")
        if (picture.starts_with("textures/")) picture.erase(0, 9);
        if (picture.ends_with(".png")) picture.erase(picture.size() - 4);
        const std::string model = item.pose.empty() || item.pose == "standing" ? "copper_golem" : "copper_golem_" + item.pose;
        add("minecraft:" + model + "#main", picture, 0xFFFFFF, [](const std::string& part, PartPose& p) {
            if (part == "root") p.offset[1] = 0.0f, p.rotation[2] = static_cast<float>(kPiD);
        });
    } else if (t == "head") {
        static const std::pair<const char*, const char*> kSkulls[] = {{"skeleton", "entity/skeleton/skeleton"}, {"wither_skeleton", "entity/skeleton/wither_skeleton"},
                                                                       {"zombie", "entity/zombie/zombie"},       {"creeper", "entity/creeper/creeper"},
                                                                       {"piglin", "entity/piglin/piglin"},       {"dragon", "entity/enderdragon/dragon"},
                                                                       {"player", "entity/player/wide/steve"}};
        for (const auto& [kind, texture] : kSkulls) {
            if (item.detail != kind) continue;
            add("minecraft:" + item.detail + (item.detail == "dragon" || item.detail.ends_with("skeleton") ? "_skull" : "_head") + "#main", skin.empty() ? std::string(texture) : skin, 0xFFFFFF, headAtRest);
        }
    } else if (t == "decorated_pot") {
        add("minecraft:decorated_pot_base#main", "entity/decorated_pot/decorated_pot_base");
        const std::vector<std::string> sherds = stack != nullptr ? potDecorations(stack->components) : std::vector<std::string>();
        add("minecraft:decorated_pot_sides#main", "entity/decorated_pot/decorated_pot_side", 0xFFFFFF, [&](const std::string& part, PartPose& p) {
            static const char* const kSides[4] = {"back", "left", "right", "front"};
            for (std::size_t i = 0; i < 4 && i < sherds.size(); ++i) {
                const std::string id = stripNamespace(sherds[i]);
                if (part == kSides[i] && id.ends_with("_pottery_sherd")) p.texture = "entity/decorated_pot/" + id.substr(0, id.size() - 14) + "_pottery_pattern";
            }
        });
    } else if (t == "banner") {  // the pole and its bar, the flag in the banner's dye, then each pattern in its own (BannerRenderer)
        add("minecraft:standing_banner#main", "entity/banner/banner_base");
        add("minecraft:standing_banner#flag", "entity/banner/base", dyeDiffuseColor(item.detail));
        if (stack != nullptr) {
            for (const auto& [pattern, dye] : bannerPatterns(*stack)) add("minecraft:standing_banner#flag", "entity/banner/" + pattern, dyeDiffuseColor(dye));
        }
    } else if (t == "shield") {  // with a base colour or patterns (from a banner): the plain plate with the banner's layers over it
        std::string base = stack != nullptr ? componentValue(stack->components, "base_color") : std::string();
        if (!base.empty() && base.front() == '"') base = base.substr(1, base.size() - 2);
        base = stripNamespace(base);
        const auto patterns = stack != nullptr ? bannerPatterns(*stack) : std::vector<std::pair<std::string, std::string>>();
        const bool decorated = !base.empty() || !patterns.empty();
        add("minecraft:shield#main", decorated ? "entity/shield/shield_base" : "entity/shield/shield_base_nopattern");
        if (decorated) add("minecraft:shield#main", "entity/shield/base", dyeDiffuseColor(base.empty() ? std::string("white") : base));
        for (const auto& [pattern, dye] : patterns) add("minecraft:shield#main", "entity/shield/" + pattern, dyeDiffuseColor(dye));
    }
    return out;
}

// The blocks the game draws with a block entity renderer, drawn here as part of the chunk with the renderer's placement; with a `pose`, as the
// renderer draws them at one moment (the quads are made afresh, not kept).
bool BlockModels::blockEntityParts(const BlockType& type, Block block, StateRender& out, const BlockEntityPose* pose) const {
    const std::string& n = type.name;
    PartAdjust adjust;  // (what the renderer's setupAnim moves, with a pose)
    const auto facingYRot = [&] {  // Direction.toYRot
        const std::string_view f = registry_.get(block, "facing");
        return f == "west" ? 90.0 : f == "north" ? 180.0 : f == "east" ? 270.0 : 0.0;
    };
    const auto turnedAboutMiddle = [](double degrees) {  // translate(0.5, 0, 0.5), Axis.YP.rotationDegrees, translate back
        return mat34Mul(mat34Mul(mat34Translate(0.5, 0.0, 0.5), mat34RotY(degrees * kPiD / 180.0)), mat34Translate(-0.5, 0.0, -0.5));
    };
    std::vector<std::pair<std::string, std::string>> models;  // model key, picture
    Mat34 post = mat34Translate(0, 0, 0);
    if (n == "chest" || n == "trapped_chest" || n == "ender_chest" || n.ends_with("copper_chest")) {  // ChestRenderer
        std::string texture = n == "chest" ? "entity/chest/normal" : n == "trapped_chest" ? "entity/chest/trapped" : n == "ender_chest" ? "entity/chest/ender"
                              : n.find("oxidized") != std::string::npos ? "entity/chest/copper_oxidized" : n.find("weathered") != std::string::npos ? "entity/chest/copper_weathered"
                              : n.find("exposed") != std::string::npos ? "entity/chest/copper_exposed" : "entity/chest/copper";  // (waxed ones look the same)
        const std::string_view half = registry_.get(block, "type");
        std::string model = "minecraft:chest#main";
        if (half == "left") model = "minecraft:double_chest_left#main", texture += "_left";
        else if (half == "right") model = "minecraft:double_chest_right#main", texture += "_right";
        models.emplace_back(model, texture);
        post = turnedAboutMiddle(-facingYRot());
        if (pose) adjust = [lid = pose->lid](const std::string& part, PartPose& p) { if (part == "lid" || part == "lock") p.rotation[0] = lid; };
    } else if (n.ends_with("shulker_box")) {  // ShulkerBoxRenderer: translate(0.5), the facing's rotation, scale(1, -1, -1), translate(0, -1, 0)
        const std::string colour = n == "shulker_box" ? std::string() : "_" + n.substr(0, n.size() - 12);
        models.emplace_back("minecraft:shulker_box#main", "entity/shulker/shulker" + colour);
        const std::string_view f = registry_.get(block, "facing");
        const double h = kPiD / 2.0;
        const Mat34 dir = f == "down" ? mat34RotX(kPiD) : f == "north" ? mat34Mul(mat34RotX(h), mat34RotZ(kPiD)) : f == "south" ? mat34RotX(h)
                          : f == "west" ? mat34Mul(mat34RotX(h), mat34RotZ(h)) : f == "east" ? mat34Mul(mat34RotX(h), mat34RotZ(-h)) : mat34Translate(0, 0, 0);
        post = mat34Mul(mat34Mul(mat34Mul(mat34Translate(0.5, 0.5, 0.5), dir), mat34Scale(1, -1, -1)), mat34Translate(0, -1, 0));
        if (pose) {
            adjust = [progress = pose->lid](const std::string& part, PartPose& p) {
                if (part == "lid") p.offset[1] = 24.0f - progress * 0.5f * 16.0f, p.rotation[1] = 270.0f * progress * static_cast<float>(kPiD / 180.0);
            };
        }
    } else if (n.ends_with("_skull") || n.ends_with("_head")) {  // SkullBlockRenderer: on the floor turned by `rotation`, on a wall a quarter off it
        const bool wall = n.find("_wall_") != std::string::npos;
        const std::string kind = wall ? n.substr(0, n.find("_wall_")) + n.substr(n.find("_wall_") + 5) : n;
        static const std::pair<const char*, const char*> kSkulls[] = {{"skeleton_skull", "entity/skeleton/skeleton"}, {"wither_skeleton_skull", "entity/skeleton/wither_skeleton"},
                                                                       {"zombie_head", "entity/zombie/zombie"},       {"creeper_head", "entity/creeper/creeper"},
                                                                       {"piglin_head", "entity/piglin/piglin"},       {"player_head", "entity/player/wide/steve"}};
        for (const auto& [name, texture] : kSkulls) {
            if (kind == name) models.emplace_back("minecraft:" + kind + "#main", pose && !pose->skin.empty() ? pose->skin : std::string(texture));
        }
        if (kind == "dragon_head") models.emplace_back("minecraft:dragon_skull#main", "entity/enderdragon/dragon");
        if (models.empty()) return false;
        if (kind == "dragon_head" || kind == "piglin_head") adjust = headAtRest;  // ponytail: they do not move when powered
        double degrees = 0.0;
        Mat34 at = mat34Translate(0.5, 0.0, 0.5);
        if (wall) {
            const std::string_view f = registry_.get(block, "facing");
            const int dx = f == "east" ? 1 : f == "west" ? -1 : 0, dz = f == "south" ? 1 : f == "north" ? -1 : 0;
            at = mat34Translate(0.5 - dx * 0.25, 0.25, 0.5 - dz * 0.25);
            degrees = std::fmod(facingYRot() + 180.0, 360.0);  // (the opposite way's segment)
        } else {
            degrees = 22.5 * std::atoi(std::string(registry_.get(block, "rotation")).c_str()) + 180.0;  // (rotation 0 faces south; checked in a capture)
        }
        post = mat34Mul(mat34Mul(at, mat34Scale(-1, -1, 1)), mat34RotY(degrees * kPiD / 180.0));  // (the head part's yRot, set by setupAnim)
    } else if (n.ends_with("_banner")) {  // BannerRenderer: translate(0.5, 0, 0.5), turned, scale(2/3, -2/3, -2/3); the flag in the dye's colour
        static const std::pair<const char*, std::uint32_t> kDyes[] = {
            {"white", 0xF9FFFE},  {"orange", 0xF9801D}, {"magenta", 0xC74EBD}, {"light_blue", 0x3AB3DA}, {"yellow", 0xFED83D}, {"lime", 0x80C71F},
            {"pink", 0xF38BAA},   {"gray", 0x474F52},   {"light_gray", 0x9D9D97}, {"cyan", 0x169C9C},    {"purple", 0x8932B8}, {"blue", 0x3C44AA},
            {"brown", 0x835432},  {"green", 0x5E7C16},  {"red", 0xB02E26},     {"black", 0x1D1D21}};  // (DyeColor.getTextureDiffuseColor)
        const bool wall = n.find("_wall_banner") != std::string::npos;
        const std::string colour = n.substr(0, n.find(wall ? "_wall_banner" : "_banner"));
        std::uint32_t rgb = 0xF9FFFE;
        for (const auto& [name, c] : kDyes) rgb = colour == name ? c : rgb;
        const double degrees = wall ? -facingYRot() : -22.5 * std::atoi(std::string(registry_.get(block, "rotation")).c_str());
        const Mat34 placed = mat34Mul(mat34Mul(mat34Translate(0.5, 0.0, 0.5), mat34RotY(degrees * kPiD / 180.0)), mat34Scale(2.0 / 3.0, -2.0 / 3.0, -2.0 / 3.0));
        const std::string kind = wall ? "minecraft:wall_banner" : "minecraft:standing_banner";
        QuadList pole = entityQuads(kind + "#main", "entity/banner/banner_base", placed);
        QuadList flag = entityQuads(kind + "#flag", "entity/banner/base", placed);
        if (!pole || !flag || pole->empty() || flag->empty()) return false;
        auto tinted = std::make_shared<std::vector<ModelQuad>>(*flag);  // (the flag takes the block's constant tint: the dye)
        for (ModelQuad& q : *tinted) q.tint = 0;
        out.tintSource = static_cast<std::uint8_t>(TintSource::Constant);
        out.tintConstant = rgb;
        for (QuadList quads : {pole, QuadList(tinted)}) {
            ModelPart part;
            ModelVariant variant;
            variant.quads = std::move(quads);
            part.variants.push_back(std::move(variant));
            part.totalWeight = 1;
            out.parts.push_back(std::move(part));
        }
        return true;  // ponytail: no patterns (they are block entity data, not kept here), the flag does not wave
    } else if (n == "bell") {  // BellRenderer: the body as the model has it, swung about the top of the bell
        models.emplace_back("minecraft:bell#main", "entity/bell/bell_body");
        if (pose) {
            adjust = [x = pose->bellX, z = pose->bellZ](const std::string& part, PartPose& p) {
                if (part == "bell_body") p.rotation[0] = x, p.rotation[2] = z;
            };
        }
    } else if (n.ends_with("copper_golem_statue")) {  // CopperGolemStatueRenderer: the pose's model, turned away from `facing`, its root upright
        const std::string stage = n.find("oxidized") != std::string::npos ? "_oxidized" : n.find("weathered") != std::string::npos ? "_weathered"
                                  : n.find("exposed") != std::string::npos ? "_exposed" : "";  // (waxed ones look the same)
        const std::string_view shape = registry_.get(block, "copper_golem_pose");
        const std::string key = shape == "standing" ? std::string("copper_golem") : "copper_golem_" + std::string(shape);
        models.emplace_back("minecraft:" + key + "#main", "entity/copper_golem/copper_golem" + stage);
        post = mat34Mul(mat34Translate(0.5, 0.0, 0.5), mat34RotY(-(facingYRot() + 180.0) * kPiD / 180.0));
        adjust = [](const std::string& part, PartPose& p) {
            if (part == "root") p.offset[1] = 0.0f, p.rotation[2] = static_cast<float>(kPiD);
        };
    } else if (n == "decorated_pot") {  // DecoratedPotRenderer: turned 180 - facing about the middle; each side its sherd's picture; the wobble
        models.emplace_back("minecraft:decorated_pot_base#main", "entity/decorated_pot/decorated_pot_base");
        models.emplace_back("minecraft:decorated_pot_sides#main", "entity/decorated_pot/decorated_pot_side");
        post = turnedAboutMiddle(180.0 - facingYRot());
        if (pose) {
            const auto& w = pose->wobble;
            post = mat34Mul(post, mat34Mul(mat34Mul(mat34Mul(mat34Mul(mat34Translate(0.5, 0.0, 0.5), mat34RotY(w[1])), mat34RotX(w[0])), mat34RotZ(w[2])), mat34Translate(-0.5, 0.0, -0.5)));
            adjust = [sherds = pose->sherds](const std::string& part, PartPose& p) {
                static const char* const kSides[4] = {"back", "left", "right", "front"};
                for (int i = 0; i < 4; ++i) {
                    if (part == kSides[i] && !sherds[static_cast<std::size_t>(i)].empty()) p.texture = sherds[static_cast<std::size_t>(i)];
                }
            };
        }
    } else if (n == "conduit") {  // ConduitRenderer: at rest a shell; active, a cage turning about a slant axis and bobbing, round an eye that faces the player
        if (!pose) {
            models.emplace_back("minecraft:conduit#shell", "entity/conduit/base");
            post = mat34Translate(0.5, 0.5, 0.5);
        } else {  // (the wind round it: Particles::renderConduitWind)
            const double a = -0.0375 * pose->conduitTime, c = std::cos(a), s = std::sin(a), len = std::sqrt(1.5), x = 0.5 / len, y = 1.0 / len, z = x, t = 1.0 - c;
            const Mat34 turn{t * x * x + c, t * x * y - s * z, t * x * z + s * y, 0, t * x * y + s * z, t * y * y + c, t * y * z - s * x, 0, t * x * z - s * y, t * y * z + s * x, t * z * z + c, 0};
            const double wave = std::sin(pose->conduitTime * 0.1) / 2.0 + 0.5;
            const Mat34 middle = mat34Translate(0.5, 0.3 + (wave * wave + wave) * 0.2, 0.5);
            const Mat34 eye = mat34Mul(mat34Mul(mat34Mul(mat34Mul(middle, mat34RotY(kPiD - pose->eyeYaw)), mat34RotX(-pose->eyePitch)), mat34RotZ(kPiD)), mat34Scale(2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0));
            const std::tuple<const char*, const char*, Mat34> both[] = {{"minecraft:conduit#cage", "entity/conduit/cage", mat34Mul(middle, turn)},
                                                                       {"minecraft:conduit#eye", pose->conduitHunts ? "entity/conduit/open_eye" : "entity/conduit/closed_eye", eye}};
            for (const auto& [key, texture, at] : both) {
                const EntityPart* model = entityModel(key);
                if (model == nullptr) return false;
                auto fresh = std::make_shared<std::vector<ModelQuad>>();
                appendEntityQuads(*model, texture, mat34Mul(at, mat34Scale(1.0 / 16.0, 1.0 / 16.0, 1.0 / 16.0)), nullptr, *fresh);
                for (std::size_t i = 0, n0 = fresh->size(); i < n0; ++i) {  // (both are drawn without culling: seen from behind too, the eye only so)
                    ModelQuad back = (*fresh)[i];
                    std::reverse(back.pos.begin(), back.pos.end());
                    std::reverse(back.uv.begin(), back.uv.end());
                    fresh->push_back(back);
                }
                ModelPart part;
                ModelVariant variant;
                variant.quads = std::move(fresh);
                part.variants.push_back(std::move(variant));
                part.totalWeight = 1;
                out.parts.push_back(std::move(part));
            }
            return true;
        }
    } else if (n == "lectern") {  // LecternRenderer: the open book (BookModel at forAnimation(0, 0.1, 0.9, 1.2)) on the slope, facing the reader
        if (registry_.get(block, "has_book") != "true") return false;
        models.emplace_back("minecraft:book#main", "entity/enchantment/enchanting_table_book");
        const double yRot = std::fmod(facingYRot() + 270.0, 360.0);  // (the facing's clockwise turn)
        post = mat34Mul(mat34Mul(mat34Mul(mat34Translate(0.5, 1.0625, 0.5), mat34RotY(-yRot * kPiD / 180.0)), mat34RotZ(67.5 * kPiD / 180.0)), mat34Translate(0.0, -0.125, 0.0));
        adjust = [](const std::string& part, PartPose& p) {  // BookModel.setupAnim
            constexpr float open = 1.25f * 1.2f, right = 0.1f, left = 0.9f;
            if (part == "left_lid") p.rotation[1] = static_cast<float>(kPiD) + open;
            else if (part == "right_lid") p.rotation[1] = -open;
            else if (part == "left_pages") p.rotation[1] = open, p.offset[0] = std::sin(open);
            else if (part == "right_pages") p.rotation[1] = -open, p.offset[0] = std::sin(open);
            else if (part == "flip_page1") p.rotation[1] = open - open * 2.0f * right, p.offset[0] = std::sin(open);
            else if (part == "flip_page2") p.rotation[1] = open - open * 2.0f * left, p.offset[0] = std::sin(open);
        };
    } else {
        return false;
    }
    bool any = false;
    for (const auto& [model, texture] : models) {
        QuadList quads;
        if (adjust) {  // (a pose: made afresh; the lectern's book is the same every time, kept under its own key)
            const std::string key = "posed|" + model + "|" + std::to_string(stateId(block));
            const auto kept = bakedModels_.find(key);
            if (!pose && kept != bakedModels_.end()) {
                quads = kept->second;
            } else if (const EntityPart* part = entityModel(model)) {
                auto fresh = std::make_shared<std::vector<ModelQuad>>();
                appendEntityQuads(*part, texture, mat34Mul(post, mat34Scale(1.0 / 16.0, 1.0 / 16.0, 1.0 / 16.0)), &adjust, *fresh);
                quads = fresh;
                if (!pose) bakedModels_[key] = quads;
            }
        } else {
            quads = entityQuads(model, texture, post);
        }
        if (!quads || quads->empty()) continue;
        ModelPart part;
        ModelVariant variant;
        variant.quads = std::move(quads);
        part.variants.push_back(std::move(variant));
        part.totalWeight = 1;
        out.parts.push_back(std::move(part));
        any = true;
    }
    return any;
}

std::optional<ItemModelInfo> BlockModels::itemModelInfo(const std::string& rawName) const {
    const std::string name = stripNamespace(rawName);
    std::lock_guard<std::mutex> lock(bakeMutex_);
    const auto model = loadModel(name);
    if (!model) return std::nullopt;
    ItemModelInfo info;
    info.generated = model->generated;
    info.builtinEntity = model->builtinEntity;
    info.display = model->display;
    if (!model->guiLight.empty()) info.guiLight = model->guiLight;
    const auto resolve = [&](std::string ref) -> std::string {
        for (int guard = 0; guard < 16 && !ref.empty() && ref[0] == '#'; ++guard) {
            const auto it = model->textures.find(ref.substr(1));
            if (it == model->textures.end()) return {};
            ref = it->second;
        }
        return ref.empty() || ref[0] == '#' ? std::string() : ref;
    };
    if (model->generated) {
        for (int i = 0; i < 16; ++i) {
            const auto it = model->textures.find("layer" + std::to_string(i));
            if (it == model->textures.end()) break;
            std::string texture = resolve(it->second);
            if (texture.empty()) texture = "missingno";
            info.layers.push_back(stripNamespace(texture));
        }
    } else if (model->elements) {
        info.quads = bakeModel(name, 0, 0, false);
    }
    if (const auto p = model->textures.find("particle"); p != model->textures.end()) info.particle = stripNamespace(resolve(p->second));
    return info;
}

std::string BlockModels::particleTexture(Block block) const {
    std::string model;
    {
        std::lock_guard<std::mutex> lock(bakeMutex_);
        const BlockStateSpec& spec = blockState(registry_.type(block).name);
        for (const auto& [key, variants] : spec.variants) {
            if (model.empty() && !variants.empty() && matchesKey(key, block)) model = variants[0].model;
        }
        for (const auto& part : spec.parts) {
            if (model.empty() && !part.variants.empty() && (!part.when || matchesWhen(*part.when, block))) model = part.variants[0].model;
        }
    }
    if (model.empty()) return {};
    const auto info = itemModelInfo(model);
    return info ? info->particle : std::string();
}

QuadList BlockModels::modelQuads(const std::string& model, int xRotation, int yRotation, bool uvlock) const {
    std::lock_guard<std::mutex> lock(bakeMutex_);
    return bakeModel(model, xRotation, yRotation, uvlock);
}

// ---------------------------------------------------------------------------------------------------------------
// Blockstates

const BlockModels::BlockStateSpec& BlockModels::blockState(const std::string& blockName) const {
    if (const auto it = blockStates_.find(blockName); it != blockStates_.end()) return it->second;
    BlockStateSpec& spec = blockStates_[blockName];
    const auto text = resources_.readText(locationOf(blockName, "blockstates/", ".json"));
    if (!text) return spec;
    const json doc = json::parse(*text, nullptr, false, true);
    if (doc.is_discarded() || !doc.is_object()) return spec;
    const auto readVariants = [](const json& j) {
        std::vector<VariantSpec> out;
        const auto one = [&](const json& v) {
            if (!v.is_object()) return;
            VariantSpec s;
            s.model = v.value("model", std::string());
            s.x = v.value("x", 0);
            s.y = v.value("y", 0);
            s.uvlock = v.value("uvlock", false);
            s.weight = std::max(1, v.value("weight", 1));
            if (!s.model.empty()) out.push_back(std::move(s));
        };
        if (j.is_array()) {
            for (const json& v : j) one(v);
        } else {
            one(j);
        }
        return out;
    };
    spec.found = true;
    if (const auto variants = doc.find("variants"); variants != doc.end() && variants->is_object()) {
        for (auto it = variants->begin(); it != variants->end(); ++it) spec.variants.emplace_back(it.key(), readVariants(it.value()));
    }
    if (const auto multipart = doc.find("multipart"); multipart != doc.end() && multipart->is_array()) {
        spec.multipart = true;
        for (const json& part : *multipart) {
            if (!part.is_object() || !part.contains("apply")) continue;
            PartSpec p;
            if (part.contains("when")) p.when = std::make_shared<json>(part["when"]);
            p.variants = readVariants(part["apply"]);
            spec.parts.push_back(std::move(p));
        }
    }
    return spec;
}

bool BlockModels::matchesKey(const std::string& key, Block block) const {
    if (key.empty()) return true;
    std::size_t pos = 0;
    while (pos <= key.size()) {
        const std::size_t comma = std::min(key.find(',', pos), key.size());
        const std::string pair = key.substr(pos, comma - pos);
        const std::size_t eq = pair.find('=');
        if (eq != std::string::npos) {
            if (registry_.get(block, std::string_view(pair).substr(0, eq)) != std::string_view(pair).substr(eq + 1)) return false;
        }
        pos = comma + 1;
    }
    return true;
}

bool BlockModels::matchesWhen(const json& when, Block block) const {
    if (!when.is_object()) return true;
    if (const auto any = when.find("OR"); any != when.end() && any->is_array()) {
        return std::any_of(any->begin(), any->end(), [&](const json& c) { return matchesWhen(c, block); });
    }
    if (const auto all = when.find("AND"); all != when.end() && all->is_array()) {
        return std::all_of(all->begin(), all->end(), [&](const json& c) { return matchesWhen(c, block); });
    }
    for (auto it = when.begin(); it != when.end(); ++it) {
        const std::string wanted = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
        const std::string_view have = registry_.get(block, it.key());
        bool ok = false;
        std::size_t pos = 0;
        while (pos <= wanted.size()) {
            const std::size_t bar = std::min(wanted.find('|', pos), wanted.size());
            std::string_view option = std::string_view(wanted).substr(pos, bar - pos);
            const bool negate = !option.empty() && option[0] == '!';
            if (negate) option.remove_prefix(1);
            if ((have == option) != negate) ok = true;
            pos = bar + 1;
        }
        if (!ok) return false;
    }
    return true;
}

const StateRender* BlockModels::bake(Block block) const {
    auto out = std::make_unique<StateRender>();
    const StateInfo& info = registry_.state(block);
    const BlockType& type = registry_.type(block);
    out->tintSource = static_cast<std::uint8_t>(tintSourceOf(type.name));
    out->tintConstant = constantTint(type.name);
    if (type.name == "redstone_wire") {  // RedStoneWireBlock.COLORS: the dust is dark red when it is off and brighter the stronger the signal
        const float f = static_cast<float>(std::atoi(std::string(registry_.get(block, "power")).c_str())) / 15.0f;
        const auto channel = [](float v) { return static_cast<std::uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f); };
        out->tintSource = static_cast<std::uint8_t>(TintSource::Constant);
        out->tintConstant = (channel(f * 0.6f + (f > 0.0f ? 0.4f : 0.3f)) << 16) | (channel(f * f * 0.7f - 0.5f) << 8) | channel(f * f * 0.6f - 0.7f);
    }
    if (type.name == "melon_stem" || type.name == "pumpkin_stem") {  // BlockColors: green when young, yellowing with age
        const auto age = static_cast<std::uint32_t>(std::atoi(std::string(registry_.get(block, "age")).c_str()));
        out->tintSource = static_cast<std::uint8_t>(TintSource::Constant);
        out->tintConstant = (age * 32) << 16 | (255 - age * 8) << 8 | age * 4;
    }
    const bool leaves = type.name.size() > 7 && type.name.compare(type.name.size() - 7, 7, "_leaves") == 0;
    // A face between two of the same see-through block is not drawn: glass and ice panes, and - the big one for forests - leaves,
    // so a solid blob of leaves is just its outer shell instead of every interior face (this is what the game's Fast graphics does).
    out->cullSame = (type.name.find("glass") != std::string::npos && type.name.find("pane") == std::string::npos) || type.name == "ice" ||
                    type.name == "blue_ice" || type.name == "frosted_ice" || type.name == "brittle_ice" || type.name == "slime_block" || type.name == "honey_block" || leaves;
    out->leaves = leaves;

    if (info.has(kStateLiquid) && (type.name == "water" || type.name == "lava")) {  // (their render shape says "invisible")
        out->kind = RenderKind::Fluid;
        out->isLava = type.name == "lava";
        out->fluidStill = layerFor(out->isLava ? "block/lava_still" : "block/water_still");
        out->fluidFlow = layerFor(out->isLava ? "block/lava_flow" : "block/water_flow");
        out->fluidTint = out->isLava ? -1 : 0;
        out->type = out->isLava ? RenderType::Opaque : RenderType::Translucent;
        out->tintSource = static_cast<std::uint8_t>(out->isLava ? TintSource::None : TintSource::Water);
    } else if (type.name == "end_portal" || type.name == "end_gateway") {
        // TheEndPortalRenderer: the portal's top at 0.75 (a gateway's six faces), its starfield. ponytail: the stars' picture fixed on the
        // face, lit full; the game's is a parallax of 16 coloured layers over the end sky (the rendertype_end_portal shader).
        out->kind = RenderKind::Model;
        const std::uint16_t stars = layerFor("entity/end_portal/end_portal");
        auto quads = std::make_shared<std::vector<ModelQuad>>();
        const auto add = [&](std::array<std::array<float, 3>, 4> p, Face face, std::int8_t cull) {
            ModelQuad q;
            q.pos = p;
            q.uv = {{{0, 0}, {0, 1}, {1, 1}, {1, 0}}};
            q.layer = stars;
            q.cullFace = cull;
            q.face = static_cast<std::uint8_t>(face);
            q.shade = false;
            q.ao = false;
            q.axial = true;
            quads->push_back(q);
        };
        const float top = type.name == "end_portal" ? 0.75f : 1.0f;
        add({{{0, top, 0}, {0, top, 1}, {1, top, 1}, {1, top, 0}}}, kUp, type.name == "end_portal" ? -1 : static_cast<std::int8_t>(kUp));
        if (type.name == "end_gateway") {
            add({{{0, 0, 1}, {0, 0, 0}, {1, 0, 0}, {1, 0, 1}}}, kDown, static_cast<std::int8_t>(kDown));
            add({{{1, 1, 0}, {1, 0, 0}, {0, 0, 0}, {0, 1, 0}}}, kNorth, static_cast<std::int8_t>(kNorth));
            add({{{0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {1, 1, 1}}}, kSouth, static_cast<std::int8_t>(kSouth));
            add({{{0, 1, 0}, {0, 0, 0}, {0, 0, 1}, {0, 1, 1}}}, kWest, static_cast<std::int8_t>(kWest));
            add({{{1, 1, 1}, {1, 0, 1}, {1, 0, 0}, {1, 1, 0}}}, kEast, static_cast<std::int8_t>(kEast));
        }
        ModelPart part;
        part.variants.push_back({quads, 1});
        part.totalWeight = 1;
        out->parts.push_back(std::move(part));
    } else if (type.name != "bell" && type.name != "lectern" && blockEntityParts(type, block, *out)) {
        out->kind = RenderKind::Model;
    } else if (!info.has(kStateHasModel) || info.has(kStateAir)) {
        out->kind = RenderKind::Nothing;
    } else {
        const BlockStateSpec& spec = blockState(type.name);
        std::vector<const std::vector<VariantSpec>*> chosen;
        if (spec.multipart) {
            for (const PartSpec& part : spec.parts) {
                if (!part.when || matchesWhen(*part.when, block)) chosen.push_back(&part.variants);
            }
        } else {
            for (const auto& [key, variants] : spec.variants) {
                if (matchesKey(key, block)) {
                    chosen.push_back(&variants);
                    break;
                }
            }
        }
        for (const auto* variants : chosen) {
            ModelPart part;
            for (const VariantSpec& v : *variants) {
                ModelVariant mv;
                mv.quads = bakeModel(v.model, v.x, v.y, v.uvlock);
                mv.weight = v.weight;
                part.totalWeight += v.weight;
                part.variants.push_back(std::move(mv));
            }
            if (!part.variants.empty()) out->parts.push_back(std::move(part));
        }
        if (type.name == "bell" || type.name == "lectern") blockEntityParts(type, block, *out);  // (the frame is a block model, the bell itself (the lectern's book) the block entity's)
        out->kind = out->parts.empty() ? RenderKind::Nothing : RenderKind::Model;

        // A single plain cube is merged greedily instead of drawn quad by quad.
        if (out->kind == RenderKind::Model && out->parts.size() == 1 && out->parts[0].variants.size() == 1 &&
            out->parts[0].variants[0].quads->size() == 6) {
            std::array<bool, kFaceCount> seen{};
            bool cube = true;
            RenderType type2 = RenderType::Opaque;
            for (const ModelQuad& q : *out->parts[0].variants[0].quads) {
                const int face = q.face;
                if (seen[static_cast<std::size_t>(face)] || q.cullFace != face || !q.shade || q.shadeFace >= 0 || !q.ao) {
                    cube = false;
                    break;
                }
                seen[static_cast<std::size_t>(face)] = true;
                // All four corners on the face plane, covering it completely, picture unturned.
                static constexpr int kAxis[kFaceCount] = {0, 0, 1, 1, 2, 2};
                static constexpr float kPlane[kFaceCount] = {1, 0, 1, 0, 1, 0};
                for (int i = 0; i < 4 && cube; ++i) {
                    for (int a = 0; a < 3; ++a) {
                        const float c = q.pos[static_cast<std::size_t>(i)][static_cast<std::size_t>(a)];
                        if (a == kAxis[face] ? !nearly(c, kPlane[face]) : !(nearly(c, 0) || nearly(c, 1))) cube = false;
                    }
                }
                static constexpr float kUv[4][2] = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
                for (int i = 0; i < 4 && cube; ++i) {
                    if (!nearly(q.uv[static_cast<std::size_t>(i)][0], kUv[i][0]) || !nearly(q.uv[static_cast<std::size_t>(i)][1], kUv[i][1])) cube = false;
                }
                if (!cube) break;
                out->faceLayer[static_cast<std::size_t>(face)] = q.layer;
                out->faceTint[static_cast<std::size_t>(face)] = q.tint;
                if (static_cast<int>(q.type) > static_cast<int>(type2)) type2 = q.type;
            }
            if (cube) {
                out->kind = RenderKind::Cube;
                out->type = type2;
            }
        }
    }
    const StateRender* raw = out.get();
    owned_.push_back(std::move(out));
    baked_.fetch_add(1, std::memory_order_relaxed);
    return raw;
}

const StateRender& BlockModels::render(Block block) const {
    const std::size_t id = stateId(block);
    std::atomic<const StateRender*>& slot = slots_[id < registry_.stateCount() ? id : 0];
    const StateRender* ready = slot.load(std::memory_order_acquire);
    if (ready != nullptr) return *ready;
    std::lock_guard<std::mutex> lock(bakeMutex_);
    ready = slot.load(std::memory_order_relaxed);
    if (ready == nullptr) {
        ready = bake(id < registry_.stateCount() ? block : Block::Air);
        slot.store(ready, std::memory_order_release);
    }
    return *ready;
}

std::vector<ModelQuad> BlockModels::posedQuads(Block block, const BlockEntityPose& pose) const {
    std::vector<ModelQuad> out;
    const StateRender& baked = render(block);  // (before the lock: it may bake)
    std::lock_guard<std::mutex> lock(bakeMutex_);
    const BlockType& type = registry_.type(block);
    StateRender posed;
    if (!blockEntityParts(type, block, posed, &pose)) return out;
    if (type.name == "bell") {  // (the frame: every part of the baked bell but its body, which came last)
        for (std::size_t i = 0; i + 1 < baked.parts.size(); ++i) {
            if (!baked.parts[i].variants.empty() && baked.parts[i].variants[0].quads) out.insert(out.end(), baked.parts[i].variants[0].quads->begin(), baked.parts[i].variants[0].quads->end());
        }
    }
    for (const ModelPart& part : posed.parts) out.insert(out.end(), part.variants[0].quads->begin(), part.variants[0].quads->end());
    return out;
}

std::vector<ModelQuad> BlockModels::iconQuads(Block block) const {
    std::vector<ModelQuad> out;
    const StateRender& state = render(block);
    if (state.kind == RenderKind::Fluid) {
        ModelQuad q;
        q.layer = state.fluidStill;
        q.tint = state.fluidTint;
        q.type = state.type;
        static constexpr int kSel[4][2] = {{0, 0}, {0, 1}, {1, 1}, {1, 0}};
        for (int i = 0; i < 4; ++i) {
            q.pos[static_cast<std::size_t>(i)] = {static_cast<float>(kSel[i][0]), 1.0f, static_cast<float>(kSel[i][1])};
            q.uv[static_cast<std::size_t>(i)] = {static_cast<float>(kSel[i][0]), static_cast<float>(kSel[i][1])};
        }
        q.face = kUp;
        out.push_back(q);
        return out;
    }
    for (const ModelPart& part : state.parts) {
        if (!part.variants.empty() && part.variants[0].quads) out.insert(out.end(), part.variants[0].quads->begin(), part.variants[0].quads->end());
    }
    return out;
}

}  // namespace falcon

// ---------------------------------------------------------------------------------------------------------------
// Biome tints

#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/legacy_noise.hpp"

namespace falcon {

void BlockModels::setBiomes(const worldgen::BiomeRegistry* biomes) {
    biomeColors_.clear();
    if (biomes == nullptr) return;
    biomeColors_.resize(biomes->size());
    if (mapsDropped_) {  // (a server's biomes, or the next world's)
        grassMap_ = colorMap(resources_, "grass"), foliageMap_ = colorMap(resources_, "foliage"), dryFoliageMap_ = colorMap(resources_, "dry_foliage");
        mapsDropped_ = false;
    }
    for (std::size_t id = 0; id < biomes->size(); ++id) {
        const worldgen::BiomeInfo& b = biomes->info(static_cast<worldgen::BiomeId>(id));
        BiomeColor& c = biomeColors_[id];
        const double t = std::clamp(static_cast<double>(b.temperature), 0.0, 1.0);
        const double d = std::clamp(static_cast<double>(b.downfall), 0.0, 1.0);
        c.grass = b.grassColor ? *b.grassColor : grassColor(t, d);
        c.foliage = b.foliageColor ? *b.foliageColor : foliageColor(t, d);
        if (b.dryFoliageColor) {
            c.dry = *b.dryFoliageColor;
        } else if (!dryFoliageMap_.empty()) {
            const double dd = d * t;
            c.dry = pixel(dryFoliageMap_, static_cast<int>((1.0 - t) * 255.0), static_cast<int>((1.0 - dd) * 255.0));
        }
        c.water = b.waterColor ? *b.waterColor : 0x3F76E4u;
        c.grassModifier = static_cast<std::uint8_t>(b.grassColorModifier);
    }
    // FALCON_LOW_MEM: the maps go again (0.56 MB); a colour asked for later (an item's icon) reads its map anew.
    if (std::getenv("FALCON_LOW_MEM") != nullptr) grassMap_ = {}, foliageMap_ = {}, dryFoliageMap_ = {}, mapsDropped_ = true;
}

bool BlockModels::fillTints(const std::shared_ptr<const BiomeGrid>* biomes, int originX, int originY, int originZ, TintGrid& out) const {
    if (biomeColors_.empty() || biomes == nullptr || !biomes[4]) return false;
    // Biome Blend: the average of the (2 r + 1) x (2 r + 1) columns round each. Every column's colours once, then sums along x and along z.
    const int radius = biomeBlend_.load(), wide = 16 + 2 * radius, side = 2 * radius + 1;
    const unsigned count = static_cast<unsigned>(side * side);
    const int y = originY + 8;
    const worldgen::BiomeTemperatureNoise& noise = worldgen::BiomeTemperatureNoise::instance();
    using Sums = std::array<std::uint16_t, 12>;  // grass, foliage, dry foliage, water: r, g, b (225 x 255 fits)
    static_assert(225 * 255 <= 65535);
    std::array<Sums, 30 * 30> all;
    const auto column = [&](int x, int z) -> Sums& { return all[static_cast<std::size_t>(z * wide + x)]; };
    for (int z = 0; z < wide; ++z) {
        for (int x = 0; x < wide; ++x) {
            const int bx = x - radius, bz = z - radius;
            const std::shared_ptr<const BiomeGrid>& near = biomes[(((bx >> 4) + 1) + 3 * ((bz >> 4) + 1))];
            const std::size_t id = (near ? near : biomes[4])->at(bx & 15, y, bz & 15);
            const BiomeColor& c = id < biomeColors_.size() ? biomeColors_[id] : biomeColors_[0];
            std::uint32_t g = c.grass;
            if (c.grassModifier == static_cast<std::uint8_t>(worldgen::GrassColorModifier::DarkForest)) {
                g = ((g & 0xFEFEFE) + 0x28340A) >> 1;
            } else if (c.grassModifier == static_cast<std::uint8_t>(worldgen::GrassColorModifier::Swamp)) {
                const double n = noise.biomeInfo((originX + bx) * 0.0225, (originZ + bz) * 0.0225);
                g = n < -0.1 ? 0x4C763Cu : 0x6A7039u;
            }
            Sums& s = column(x, z);
            const std::uint32_t colors[4] = {g, c.foliage, c.dry, c.water};
            for (std::size_t k = 0; k < 12; ++k) s[k] = static_cast<std::uint16_t>((colors[k / 3] >> (16 - 8 * (k % 3))) & 0xFF);
        }
    }
    const auto slide = [&](bool alongX, int lines) {  // each place becomes the sum of itself and the side - 1 after it
        for (int line = 0; line < lines; ++line) {
            const auto at = [&](int i) -> Sums& { return alongX ? column(i, line) : column(line, i); };
            Sums sum{};
            for (int i = 0; i < side - 1; ++i) for (std::size_t k = 0; k < 12; ++k) sum[k] = static_cast<std::uint16_t>(sum[k] + at(i)[k]);
            for (int i = 0; i < 16; ++i) {
                const Sums first = at(i);
                for (std::size_t k = 0; k < 12; ++k) {
                    sum[k] = static_cast<std::uint16_t>(sum[k] + (side == 1 ? first[k] : at(i + side - 1)[k]));
                    at(i)[k] = sum[k];
                    sum[k] = static_cast<std::uint16_t>(sum[k] - first[k]);
                }
            }
        }
    };
    slide(true, wide);
    slide(false, 16);
    for (int z = 0; z < 16; ++z) {
        for (int x = 0; x < 16; ++x) {
            const Sums& s = column(x, z);
            const auto pack = [&](std::size_t k) { return ((s[k] / count) << 16) | ((s[k + 1] / count) << 8) | (s[k + 2] / count); };
            const std::size_t i = static_cast<std::size_t>(z * 16 + x);
            out.grass[i] = pack(0);
            out.foliage[i] = pack(3);
            out.dryFoliage[i] = pack(6);
            out.water[i] = pack(9);
        }
    }
    return true;
}

}  // namespace falcon
