#include "falcon/assets/data_packs.hpp"
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/block_containers.hpp"
#include "falcon/world/hanging.hpp"

#include <sstream>
#include <nlohmann/json.hpp>

#include <cmath>
#include <fstream>

// GameSession: item frames in a world played here (ItemFrame, HangingEntity, ItemFrameItem): hung on any face of a solid block (walls, floors,
// ceilings), a right click puts the held item in (one) or turns it an eighth, a hit knocks the item out and then the frame down; a frame whose
// block goes falls; a comparator behind the block reads it.
// ponytail: no map markers for framed maps, invulnerable frames not kept.

namespace falcon {
namespace {

using hanging::kStep;  // (Face: east, west, up, down, south, north)

Aabb frameBox(const GameSession::LocalFrame& f) { return hanging::frameBox(f.pos, f.face, session::mapIdOf(f.item) >= 0); }

// Where the ray from `eye` along `look` enters the box, if it does within `maxT`; -1 when it does not.
double rayBox(const std::array<double, 3>& eye, const std::array<double, 3>& look, const Aabb& b, double maxT) {
    double t0 = 0.0, t1 = maxT;
    const double lo[3] = {b.minX, b.minY, b.minZ}, hi[3] = {b.maxX, b.maxY, b.maxZ};
    for (std::size_t k = 0; k < 3; ++k) {
        if (std::abs(look[k]) < 1e-12) {
            if (eye[k] < lo[k] || eye[k] > hi[k]) return -1.0;
            continue;
        }
        double a = (lo[k] - eye[k]) / look[k], c = (hi[k] - eye[k]) / look[k];
        if (a > c) std::swap(a, c);
        t0 = std::max(t0, a), t1 = std::min(t1, c);
        if (t0 > t1) return -1.0;
    }
    return t0;
}

int ccwOf(int face) { return face == kNorth ? kWest : face == kWest ? kSouth : face == kSouth ? kEast : kNorth; }  // (Direction.getCounterClockWise)

// Painting.calculateBoundingBox: from the cell's middle against the wall, half a block along the counter-clockwise side for an even width and up
// for an even height; 1/16 thick.
std::array<double, 3> paintingMiddle(const GameSession::LocalPainting& p) {
    const int* n = kStep[p.face];
    const int* a = kStep[ccwOf(p.face)];
    const double ow = p.width % 2 == 0 ? 0.5 : 0.0, oh = p.height % 2 == 0 ? 0.5 : 0.0;
    return {p.pos[0] + 0.5 - n[0] * 0.46875 + a[0] * ow, p.pos[1] + 0.5 + oh, p.pos[2] + 0.5 - n[2] * 0.46875 + a[2] * ow};
}
Aabb paintingBox(const GameSession::LocalPainting& p) {
    const std::array<double, 3> c = paintingMiddle(p);
    const int* n = kStep[p.face];
    const double hx = n[0] != 0 ? 1.0 / 32.0 : p.width / 2.0, hz = n[2] != 0 ? 1.0 / 32.0 : p.width / 2.0, hy = p.height / 2.0;
    return {c[0] - hx, c[1] - hy, c[2] - hz, c[0] + hx, c[1] + hy, c[2] + hz};
}

}  // namespace

// ItemFrameItem.useOn (HangingEntityItem): on a wall face, in the cell in front of it, if the wall holds it and no frame is there.
bool GameSession::placeFrame() {
    ItemStack& held = inventory_.selectedItem();
    const std::string name = held.isEmpty() ? std::string() : held.type().name;
    if ((name != "item_frame" && name != "glow_item_frame") || !target_) return false;
    if (!registry_->state(renderer_.level().block(target_->x, target_->y, target_->z)).has(kStateFullCollision)) return false;
    const std::array<int, 3> at = target_->placePosition();
    if (!registry_->state(renderer_.level().block(at[0], at[1], at[2])).has(kStateReplaceable)) return false;
    for (const LocalFrame& f : frames_) {
        if (f.dimension == dimension_ && f.pos == at && f.face == target_->face) return false;
    }
    frames_.push_back({at, target_->face, name == "glow_item_frame", ItemStack(), 0, dimension_});
    const std::array<double, 3> where = {at[0] + 0.5, at[1] + 0.5, at[2] + 0.5};
    playWorldSound(name == "glow_item_frame" ? "entity.glow_item_frame.place" : "entity.item_frame.place", SoundSource::Blocks, 1.0f, 1.0f, &where);
    if (!creative()) held.shrink(1);
    if (held.isEmpty()) held = ItemStack();
    swingArm();
    return true;
}

// The frame the eyes' ray meets first within `maxDistance` (its index), or -1.
int GameSession::pickFrame(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    int best = -1;
    double bestT = maxDistance;
    for (std::size_t i = 0; i < frames_.size(); ++i) {
        if (frames_[i].dimension != dimension_) continue;
        const double t = rayBox(eye, look, frameBox(frames_[i]), bestT);
        if (t >= 0.0 && t < bestT) best = static_cast<int>(i), bestT = t;
    }
    if (distance != nullptr) *distance = bestT;
    return best;
}

// ItemFrame.interact: the held item goes in (one of it; a map in a frame is shown whole), or what is in it turns an eighth.
void GameSession::useFrame(int index) {
    LocalFrame& f = frames_[static_cast<std::size_t>(index)];
    if (f.fixed) return;
    const std::array<double, 3> where = {f.pos[0] + 0.5, f.pos[1] + 0.5, f.pos[2] + 0.5};
    const std::string prefix = f.glow ? "entity.glow_item_frame." : "entity.item_frame.";
    if (f.item.isEmpty()) {
        ItemStack& held = inventory_.selectedItem();
        if (held.isEmpty()) return;
        f.item = held;
        f.item.count = 1;
        if (!creative()) held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
        playWorldSound(prefix + "add_item", SoundSource::Blocks, 1.0f, 1.0f, &where);
    } else {
        f.rotation = (f.rotation + 1) & 7;
        playWorldSound(prefix + "rotate_item", SoundSource::Blocks, 1.0f, 1.0f, &where);
    }
    if (redstone_) redstone_->blockChanged(f.pos[0], f.pos[1], f.pos[2]);  // (updateNeighbourForOutputSignal: comparators read it again)
    swingArm();
}

// ItemFrame.hurt: the item is knocked out first; an empty frame comes down (its item drops outside creative).
void GameSession::hitFrame(int index) {
    LocalFrame& f = frames_[static_cast<std::size_t>(index)];
    if (f.fixed && !creative()) return;
    const int* n = kStep[f.face];
    const double x = f.pos[0] + 0.5 - n[0] * 0.3, y = f.pos[1] + 0.5 - n[1] * 0.3, z = f.pos[2] + 0.5 - n[2] * 0.3;
    const std::array<int, 3> cell = f.pos;
    const auto notify = [&] { if (redstone_) redstone_->blockChanged(cell[0], cell[1], cell[2]); };  // (comparators reading the frame look again)
    const std::array<double, 3> where = {x, y, z};
    const std::string prefix = f.glow ? "entity.glow_item_frame." : "entity.item_frame.";
    const auto drop = [&](const ItemStack& stack) { itemEntities_.spawn(stack, x, y, z, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f); };
    if (!f.item.isEmpty()) {
        if (!creative()) drop(f.item);
        f.item = ItemStack();
        f.rotation = 0;
        playWorldSound(prefix + "remove_item", SoundSource::Blocks, 1.0f, 1.0f, &where);
        notify();
        return;
    }
    playWorldSound(prefix + "break", SoundSource::Blocks, 1.0f, 1.0f, &where);
    if (!creative()) {
        if (const auto item = itemRegistry().find(f.glow ? "glow_item_frame" : "item_frame")) drop(ItemStack(*item, 1));
    }
    frames_.erase(frames_.begin() + index);
    notify();
}

// HangingEntity.tick (every 100 ticks in the game; every second here): a frame whose wall is gone, or whose cell was filled, falls with what it held.
void GameSession::tickFrames() {
    if (remote_ || (frames_.empty() && paintings_.empty()) || gameTime_ % 20 != 0) return;
    for (int i = static_cast<int>(frames_.size()) - 1; i >= 0; --i) {
        LocalFrame& f = frames_[static_cast<std::size_t>(i)];
        if (f.fixed || f.dimension != dimension_ || !renderer_.level().isLoaded(f.pos[0], f.pos[2])) continue;
        const int* n = kStep[f.face];
        const bool wall = registry_->state(renderer_.level().block(f.pos[0] - n[0], f.pos[1] - n[1], f.pos[2] - n[2])).has(kStateFullCollision);
        const bool room = registry_->state(renderer_.level().block(f.pos[0], f.pos[1], f.pos[2])).has(kStateReplaceable);
        if (wall && room) continue;
        if (!f.item.isEmpty()) hitFrame(i);  // (the item first, then the frame)
        hitFrame(i);
    }
    for (int i = static_cast<int>(paintings_.size()) - 1; i >= 0; --i) {  // (a painting whose wall or room is gone)
        const LocalPainting& p = paintings_[static_cast<std::size_t>(i)];
        if (p.dimension != dimension_ || !renderer_.level().isLoaded(p.pos[0], p.pos[2])) continue;
        if (!paintingFits(p)) breakPainting(i);
    }
}

// ItemFrameRenderer: the frame and what is in it (a map whole, turned by quarters).
void GameSession::renderFrames(const std::array<double, 3>& camPos) {
    if (!mobs_ || frames_.empty()) return;
    for (const LocalFrame& f : frames_) {
        if (f.dimension != dimension_ || !renderer_.isChunkRendered(chunkOf(f.pos[0]), chunkOf(f.pos[2]))) continue;
        const int* n = kStep[f.face];
        const std::array<double, 3> middle = {f.pos[0] + 0.5 - n[0] * 0.46875, f.pos[1] + 0.5 - n[1] * 0.46875, f.pos[2] + 0.5 - n[2] * 0.46875};
        const float yaw = f.face == kNorth ? 180.0f : f.face == kSouth ? 0.0f : f.face == kWest ? 90.0f : f.face == kEast ? 270.0f : 0.0f;
        const float pitch = f.face == kUp ? -90.0f : f.face == kDown ? 90.0f : 0.0f;  // (ItemFrameRenderer: xRot -90 * the step up)
        const Texture2D* icon = nullptr;
        const bool map = session::mapIdOf(f.item) >= 0;
        if (map) {
            icon = mapTexture(f.item, true);
        }
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(f.pos[0], f.pos[1], f.pos[2], sky, block);
        if (!f.invisible || map)  // ponytail: a map in one that cannot be seen keeps its frame
        mobs_->renderItemFrame(renderer_.viewProjection(), camPos, f.glow, middle, yaw, icon, map ? (f.rotation % 4) * 2 : f.rotation,
                               f.glow ? std::array<float, 3>{1.0f, 1.0f, 1.0f} : entityLightColor(sky, block, static_cast<float>(services_.options.gamma)), map ? 0.5 : 0.25,
                               pitch);
        if (!map && !f.item.isEmpty()) {  // (the item's own model, as the game draws it: a block is a block)
            // ponytail: the frame's place stands for its entity id (the dial's spin).
            renderFramedItem(camPos, f.item, middle, yaw, pitch, f.rotation, f.glow ? 15 : sky, f.glow ? 15 : block,
                             static_cast<int>(static_cast<unsigned>(f.pos[0]) * 73856093u ^ static_cast<unsigned>(f.pos[1]) * 19349663u ^ static_cast<unsigned>(f.pos[2]) * 83492791u));
        }
    }
}

void GameSession::renderFramedItem(const std::array<double, 3>& camPos, const ItemStack& item, const std::array<double, 3>& middle, float yaw, float pitch, int rotation, int sky, int block, int seed) {
    const double up = -static_cast<double>(pitch) / 90.0, radians = static_cast<double>(yaw) * 3.14159265358979 / 180.0;
    const std::array<double, 3> out = {up != 0.0 ? 0.0 : -std::sin(radians), up, up != 0.0 ? 0.0 : std::cos(radians)};
    // A compass turns with the frame (ItemFrame.getVisualRotationYInDegrees): the way it faces, plus an eighth a click. A frame on the floor faces 0.
    const ItemDials::At at{middle[0], middle[2], (pitch == 90.0f ? 0.0f : yaw + 180.0f) + static_cast<float>(rotation) * 45.0f};
    hand_.renderFramed(renderer_, renderer_.viewProjection(), item, {middle[0] - camPos[0], middle[1] - camPos[1], middle[2] - camPos[2]}, out, yaw, pitch, rotation, sky, block,
                       itemIcons_.dials.model(item, &at, seed));
}

// ShelfRenderer: the items on the shelves within 64 blocks of the camera, each a quarter size with its ON_SHELF transform, centred on the shelf's height.
// ponytail: align_items_to_bottom is not kept (always centred).
void GameSession::renderShelves(const std::array<double, 3>& camPos) {
    constexpr std::string_view kNames[4] = {"north", "east", "south", "west"};
    constexpr int kYaw[4] = {180, 270, 0, 90};
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Shelf) continue;
        const double dx = pos[0] + 0.5 - camPos[0], dy = pos[1] + 0.5 - camPos[1], dz = pos[2] + 0.5 - camPos[2];
        if (dx * dx + dy * dy + dz * dz >= 64.0 * 64.0 || !renderer_.isChunkRendered(chunkOf(pos[0]), chunkOf(pos[2]))) continue;
        if (storage->items.item(0).isEmpty() && storage->items.item(1).isEmpty() && storage->items.item(2).isEmpty()) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        if (!isShelfBlock(registry_->type(block).name)) continue;
        const std::string_view facingName = registry_->get(block, "facing");
        int facing = -1;
        for (int f = 0; f < 4; ++f) {
            if (facingName == kNames[f]) facing = f;
        }
        if (facing < 0) continue;
        int sky = 15, blockLight = 0;
        renderer_.lightAtWithCarried(pos[0], pos[1], pos[2], sky, blockLight);
        for (int i = 0; i < 3; ++i) {
            const ItemStack& item = storage->items.item(i);
            if (item.isEmpty()) continue;
            const std::array<double, 2> off = shelfItemOffset(facing, i);
            const std::array<double, 3> middle = {pos[0] + 0.5 + off[0] - camPos[0], pos[1] + 0.5 - camPos[1], pos[2] + 0.5 + off[1] - camPos[2]};
            hand_.renderOnShelf(renderer_, renderer_.viewProjection(), item, middle, static_cast<float>(kYaw[facing]), sky, blockLight);
        }
    }
}

// The painting variants (data/minecraft/painting_variant, `#placeable` for the ones a painting item picks from), read once.
const std::vector<GameSession::PaintingVariant>& GameSession::paintingVariants() {
    if (paintingVariantsRead_) return paintingVariants_;
    paintingVariantsRead_ = true;
    const std::filesystem::path root = dataRoot_ / "data" / "minecraft";
    std::vector<std::string> placeable;
    if (std::istringstream in = datapacks::open(root / "tags" / "painting_variant" / "placeable.json"); in) {
        const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
        if (doc.is_object() && doc.contains("values")) {
            for (const auto& v : doc["values"]) {
                if (v.is_string()) placeable.push_back(v.get<std::string>());
            }
        }
    }
    for (std::string id : placeable) {
        if (id.starts_with("minecraft:")) id.erase(0, 10);
        if (auto v = paintingVariant(id)) paintingVariants_.push_back(std::move(*v));
    }
    return paintingVariants_;
}

// One painting variant by its id without the namespace (data/minecraft/painting_variant/<id>.json), placeable or not; none if the game has no such variant.
std::optional<GameSession::PaintingVariant> GameSession::paintingVariant(const std::string& id) const {
    if (id.empty() || id.find_first_of("/\\.") != std::string::npos) return std::nullopt;  // (an id, not a path)
    std::istringstream in = datapacks::open(dataRoot_ / "data" / "minecraft" / "painting_variant" / (id + ".json"));
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    if (!doc.is_object()) return std::nullopt;
    std::string asset = doc.value("asset_id", id);
    if (asset.starts_with("minecraft:")) asset.erase(0, 10);
    return PaintingVariant{id, asset, doc.value("width", 1), doc.value("height", 1)};
}

// HangingEntity.survives for a painting: room for it (nothing solid where it hangs, no other hanging thing in the way) and a solid wall behind
// every block of it.
bool GameSession::paintingFits(const LocalPainting& p) const {
    const std::array<double, 3> c = paintingMiddle(p);
    const int* n = kStep[p.face];
    const int* a = kStep[ccwOf(p.face)];
    for (int u = 0; u < p.width; ++u) {
        for (int v = 0; v < p.height; ++v) {
            const double ou = u - (p.width - 1) / 2.0, ov = v - (p.height - 1) / 2.0;
            const int x = static_cast<int>(std::floor(c[0] + a[0] * ou)), y = static_cast<int>(std::floor(c[1] + ov)), z = static_cast<int>(std::floor(c[2] + a[2] * ou));
            if (!registry_->state(renderer_.level().block(x, y, z)).has(kStateReplaceable)) return false;
            if (!registry_->state(renderer_.level().block(x - n[0], y, z - n[2])).has(kStateFullCollision)) return false;
        }
    }
    const Aabb box = paintingBox(p);
    for (const LocalPainting& o : paintings_) {
        if (&o != &p && o.dimension == p.dimension && paintingBox(o).intersects(box)) return false;
    }
    for (const LocalFrame& f : frames_) {
        if (f.dimension == p.dimension && frameBox(f).intersects(box)) return false;
    }
    return true;
}

// PaintingItem.useOn -> Painting.create: of the placeable variants that fit there, one of the largest, at random; then the item's own
// `painting/variant` (any variant, placeable or not) replaces that pick, and nothing is hung if it does not fit.
bool GameSession::placePainting() {
    ItemStack& held = inventory_.selectedItem();
    if (held.isEmpty() || held.type().name != "painting" || !target_ || target_->face == kUp || target_->face == kDown) return false;
    LocalPainting p;
    p.pos = target_->placePosition();
    p.face = target_->face;
    p.dimension = dimension_;
    std::vector<const PaintingVariant*> fitting;
    int largest = 0;
    for (const PaintingVariant& v : paintingVariants()) {
        p.width = v.width, p.height = v.height;
        if (!paintingFits(p)) continue;
        fitting.push_back(&v);
        largest = std::max(largest, v.width * v.height);
    }
    std::erase_if(fitting, [largest](const PaintingVariant* v) { return v->width * v->height < largest; });
    if (fitting.empty()) return false;
    const PaintingVariant& chosen = *fitting[static_cast<std::size_t>(std::uniform_int_distribution<int>(0, static_cast<int>(fitting.size()) - 1)(rng_))];
    p.asset = chosen.asset, p.width = chosen.width, p.height = chosen.height;
    if (const auto wanted = paintingVariant(hanging::paintingVariantOf(held))) {
        p.asset = wanted->asset, p.width = wanted->width, p.height = wanted->height;
        if (!paintingFits(p)) return false;
    }
    paintings_.push_back(p);
    const std::array<double, 3> where = paintingMiddle(p);
    playWorldSound("entity.painting.place", SoundSource::Blocks, 1.0f, 1.0f, &where);
    if (!creative()) held.shrink(1);
    if (held.isEmpty()) held = ItemStack();
    swingArm();
    return true;
}

int GameSession::pickPainting(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance) const {
    int best = -1;
    double bestT = maxDistance;
    for (std::size_t i = 0; i < paintings_.size(); ++i) {
        if (paintings_[i].dimension != dimension_) continue;
        const double t = rayBox(eye, look, paintingBox(paintings_[i]), bestT);
        if (t >= 0.0 && t < bestT) best = static_cast<int>(i), bestT = t;
    }
    return best;
}

// Painting.dropItem: a hit takes it down (the painting drops outside creative).
void GameSession::breakPainting(int index) {
    const LocalPainting p = paintings_[static_cast<std::size_t>(index)];
    paintings_.erase(paintings_.begin() + index);
    const std::array<double, 3> where = paintingMiddle(p);
    playWorldSound("entity.painting.break", SoundSource::Blocks, 1.0f, 1.0f, &where);
    if (!creative()) {
        const int* n = kStep[p.face];  // (a quarter block out from the wall, so it does not start inside it)
        if (const auto item = itemRegistry().find("painting")) {
            itemEntities_.spawn(ItemStack(*item, 1), where[0] + n[0] * 0.25, where[1], where[2] + n[2] * 0.25, 0.0, 0.1, 0.0, 10, randomFloat() * 6.2831855f);
        }
    }
}

void GameSession::renderPaintings(const std::array<double, 3>& camPos) {
    if (!mobs_) return;
    for (const LocalPainting& p : paintings_) {
        if (p.dimension != dimension_ || !renderer_.isChunkRendered(chunkOf(p.pos[0]), chunkOf(p.pos[2]))) continue;
        const float yaw = p.face == kNorth ? 180.0f : p.face == kSouth ? 0.0f : p.face == kWest ? 90.0f : 270.0f;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(p.pos[0], p.pos[1], p.pos[2], sky, block);
        mobs_->renderPainting(renderer_.viewProjection(), camPos, p.asset, p.width, p.height, paintingMiddle(p), yaw,
                              entityLightColor(sky, block, static_cast<float>(services_.options.gamma)));
    }
}

NbtTag GameSession::paintingsToNbt() const {
    std::vector<NbtTag> list;
    for (const LocalPainting& p : paintings_) {
        NbtTag t = NbtTag::compound();
        t.put("x", NbtTag::ofInteger(NbtTag::Type::Int, p.pos[0])).put("y", NbtTag::ofInteger(NbtTag::Type::Int, p.pos[1])).put("z", NbtTag::ofInteger(NbtTag::Type::Int, p.pos[2]));
        t.put("face", NbtTag::ofInteger(NbtTag::Type::Byte, p.face)).put("asset", NbtTag::ofString(p.asset));
        t.put("width", NbtTag::ofInteger(NbtTag::Type::Int, p.width)).put("height", NbtTag::ofInteger(NbtTag::Type::Int, p.height)).put("dimension", NbtTag::ofInteger(NbtTag::Type::Int, p.dimension));
        if (!p.variant.empty()) t.put("variant", NbtTag::ofString(p.variant));
        if (p.origin.type == NbtTag::Type::ByteArray) t.put("origin", p.origin);
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

void GameSession::paintingsFromNbt(const NbtTag& list) {
    for (const NbtTag& t : list.items) {
        LocalPainting p;
        p.pos = {static_cast<int>(t.getInt("x")), static_cast<int>(t.getInt("y")), static_cast<int>(t.getInt("z"))};
        p.face = static_cast<int>(t.getInt("face")) % 6;
        p.asset = t.getString("asset", "kebab");
        p.width = std::max(1, static_cast<int>(t.getInt("width", 1)));
        p.height = std::max(1, static_cast<int>(t.getInt("height", 1)));
        p.dimension = static_cast<int>(t.getInt("dimension"));
        p.variant = t.getString("variant");
        if (const NbtTag* origin = t.get("origin")) p.origin = *origin;
        paintings_.push_back(std::move(p));
    }
}

NbtTag GameSession::framesToNbt() const {
    std::vector<NbtTag> list;
    for (const LocalFrame& f : frames_) {
        NbtTag t = f.item.isEmpty() ? NbtTag::compound() : stackToNbt(f.item);
        t.put("x", NbtTag::ofInteger(NbtTag::Type::Int, f.pos[0])).put("y", NbtTag::ofInteger(NbtTag::Type::Int, f.pos[1])).put("z", NbtTag::ofInteger(NbtTag::Type::Int, f.pos[2]));
        t.put("face", NbtTag::ofInteger(NbtTag::Type::Byte, f.face)).put("glow", NbtTag::ofBool(f.glow)).put("rotation", NbtTag::ofInteger(NbtTag::Type::Byte, f.rotation));
        t.put("dimension", NbtTag::ofInteger(NbtTag::Type::Int, f.dimension)).put("hasItem", NbtTag::ofBool(!f.item.isEmpty()));
        if (f.invisible) t.put("invisible", NbtTag::ofBool(true));
        if (f.fixed) t.put("fixed", NbtTag::ofBool(true));
        if (f.origin.type == NbtTag::Type::ByteArray) t.put("origin", f.origin);
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

void GameSession::framesFromNbt(const NbtTag& list) {
    for (const NbtTag& t : list.items) {
        LocalFrame f;
        f.pos = {static_cast<int>(t.getInt("x")), static_cast<int>(t.getInt("y")), static_cast<int>(t.getInt("z"))};
        f.face = static_cast<int>(t.getInt("face")) % 6;
        f.glow = t.getInt("glow") != 0;
        f.rotation = static_cast<int>(t.getInt("rotation")) & 7;
        f.dimension = static_cast<int>(t.getInt("dimension"));
        f.invisible = t.getBool("invisible"), f.fixed = t.getBool("fixed");
        if (const NbtTag* origin = t.get("origin")) f.origin = *origin;
        if (t.getInt("hasItem") != 0) f.item = stackFromNbt(t);
        frames_.push_back(std::move(f));
    }
}

}  // namespace falcon
