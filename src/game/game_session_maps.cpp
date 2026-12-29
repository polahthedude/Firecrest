#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include "falcon/platform/system_info.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <future>

// GameSession: the maps of a world played here (EmptyMapItem, MapItem, MapItemSavedData): an empty map used makes map number N centred on its
// grid square; one held (main hand or off hand) is painted as the player walks (world/maps.cpp); its picture is drawn in the hand.

namespace falcon {

int session::mapIdOf(const ItemStack& stack) {
    if (stack.isEmpty() || !isFilledMapItem(stack.type().name)) return -1;
    for (const auto& [name, entry] : componentEntries(stack.components)) {
        if (name != "map_id") continue;
        const std::size_t at = entry.find_last_of("=:");
        return at == std::string::npos ? -1 : std::atoi(entry.c_str() + at + 1);
    }
    return -1;
}

void GameSession::ensureMapColors() {
    if (mapColorsTried_) return;
    mapColorsTried_ = true;
    if (!mapColors_.load(dataRoot_, *registry_)) log::line("maps: no map-colors.txt in the game data (tools/worldgen_truth/map_colors.ps1 writes it): maps stay blank\n");
}

// EmptyMapItem.use: map number N at scale 0 round the player's block, the empty map used up (the new one replaces it, or goes into the inventory).
bool GameSession::useEmptyMap() {
    ItemStack& held = inventory_.selectedItem();
    if (held.isEmpty() || held.type().name != "map") return false;
    const auto filled = itemRegistry().find("filled_map");
    if (!filled) return false;
    ensureMapColors();
    const int id = nextMapId_++;
    maps_[id] = createMap(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.z)), 0, dimension_);
    ItemStack map(*filled, 1);
    map.components = editComponents("", {}, "map_id", std::to_string(id));
    if (!creative()) held.shrink(1);
    if (held.isEmpty()) held = map;
    else if (!inventory_.add(map)) itemEntities_.spawn(map, player_.x, player_.eyeY() - 0.3, player_.z, 0.0, 0.1, 0.0, 40, randomFloat() * 6.2831855f);
    playWorldSound("ui.cartography_table.take_result", SoundSource::Players, 1.0f, 1.0f);
    swingArm();
    return true;
}

// (Not on the Wii: its threads take no turns, and a dimension left lets go of the structures the search reads.)
bool GameSession::mapsAside() {
#if defined(__wii__)
    return false;
#elif defined(__3DS__)
    return true;
#else
    static const bool aside = std::getenv("FALCON_LOW_MEM") == nullptr;
    return aside;
#endif
}

// MapItem.inventoryTick: a map in the selected slot or the off hand is painted round the player (in its own dimension, unless locked).
void GameSession::tickMaps() {
    if (remote_ || (maps_.empty() && !info_.fromGame)) return;
    paintMapPreviews(256);  // (~8 ms on the Wii; a map is done in ~3 s)
    // MapItem.onCraftedPostProcess: a map extended in the crafting grid (map_post_processing 1) becomes a new map a scale further out, as at
    // the cartography table, once it is in the inventory.
    for (int i = 0; i < Inventory::kSize; ++i) {
        ItemStack& stack = inventory_.item(i);
        if (stack.isEmpty() || stack.components.find("map_post_processing") == std::string::npos) continue;
        const MapData* data = mapDataOf(stack);
        stack.components = editComponents(stack.components, {"map_post_processing"});
        if (data == nullptr || data->locked || data->scale >= 4) continue;
        maps_[nextMapId_] = createMap(data->centerX, data->centerZ, data->scale + 1, data->dimension);
        maps_[nextMapId_].unlimitedTracking = data->unlimitedTracking;  // (MapItemSavedData.scaled keeps it)
        stack.components = editComponents(stack.components, {"map_id"}, "map_id", std::to_string(nextMapId_++));
    }
    for (const ItemStack* stack : {&inventory_.selectedItem(), &inventory_.item(Inventory::kOffhand)}) {
        const auto it = mapAt(session::mapIdOf(*stack));
        if (it == maps_.end() || it->second.dimension != dimension_) continue;
        ensureMapColors();
        updateMap(it->second, renderer_.level(), *registry_, mapColors_, player_.x, player_.z, rules().ceiling);
        // (checkBanners) ponytail: every marked banner whose chunk is in, not only those in the columns painted this tick
        checkBanners(it->second, [&](const std::array<int, 3>& pos) -> std::optional<MapBanner> {
            if (renderer_.level().chunk({chunkOf(pos[0]), chunkOf(pos[2])}) == nullptr) {
                for (const MapBanner& b : it->second.banners) {
                    if (b.pos == pos) return b;  // (not loaded: kept as it was)
                }
            }
            return bannerAt(pos);
        });
    }
}

// MapBanner.fromWorld: the banner standing at `pos` (its colour from the block, its name from the block entity); none for another block.
std::optional<MapBanner> GameSession::bannerAt(const std::array<int, 3>& pos) const {
    std::string name = registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name;
    if (!name.ends_with("_banner")) return std::nullopt;
    name.resize(name.size() - 7);
    if (name.ends_with("_wall")) name.resize(name.size() - 5);
    MapBanner banner{pos, name, {}};
    if (const BlockStorage* s = const_cast<GameSession*>(this)->storages_.find(pos)) banner.name = s->data.getString("CustomName");
    return banner;
}

// MapItem.useOn: a map used on a banner marks it on the map, or takes its marker off (MapItemSavedData.toggleBanner); off the map nothing
// happens and the arm does not swing. True when the click was the map's.
bool GameSession::useMapOnBanner(int x, int y, int z) {
    const auto it = mapAt(session::mapIdOf(inventory_.selectedItem()));
    if (it == maps_.end()) return false;
    const auto banner = bannerAt({x, y, z});
    if (!banner) return false;
    if (toggleBanner(it->second, *banner)) swingArm();
    return true;
}

// ExplorationMapFunction.apply (a trade's given_item_modifier, a chest's loot): the nearest start of the destination's structures within the
// search radius (in chunks) round exploreOrigin_ becomes a new map of the zoom centred on its grid square, tracking unlimited, with its
// biome preview and the target's decoration turned 180. Unless it says skip_existing_chunks false (buried treasure), a structure an earlier
// map leads to does not count (StructureStart.canBeReferenced: one map each), so the next map shows another.
bool GameSession::exploreMap(ItemStack& stack, const nlohmann::json& m) {
    const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get();
    const worldgen::OverworldGenerator* generator = activeGenerator();
    if (pipeline == nullptr || generator == nullptr) return false;
    const std::vector<int> wanted = pipeline->structures().structuresNamed(m.value("destination", std::string("#minecraft:on_treasure_maps")));
    if (wanted.empty()) return false;
    const auto& o = exploreOrigin_;
    const auto taken = [&](const StructureSystem::Located& l) { return mapTargets_.contains({dimension_, l.x, l.z}); };
    const bool fresh = m.value("skip_existing_chunks", true);
    const int radius = m.value("search_radius", 50);
    std::optional<StructureSystem::Located> found;
    if (!mapsMayWait_ && !mapSearch_ && mapsFound_.empty()) {
        found = pipeline->locate(wanted, o[0], o[1], o[2], radius, fresh ? std::function<bool(const StructureSystem::Located&)>(taken) : nullptr);
    } else {
        const std::string of = std::to_string(dimension_) + ' ' + std::to_string(o[0]) + ' ' + std::to_string(o[1]) + ' ' + std::to_string(o[2]) + ' ' + std::to_string(mapsAsked_++) + m.dump();
        for (;;) {
            if (mapSearch_ && (!mapsMayWait_ || mapSearch_->found.wait_for(std::chrono::seconds(0)) == std::future_status::ready)) {
                mapsFound_[mapSearch_->of] = mapSearch_->found.get();
                mapSearch_.reset();
            }
            if (const auto known = mapsFound_.find(of); known != mapsFound_.end()) {
                found = known->second;
                if (!found || !fresh || !taken(*found)) break;
                mapsFound_.erase(known);  // (another map has led there meanwhile)
            }
            if (!mapSearch_) {
                nextThreadMakesChunks(0);
                mapSearch_.emplace(MapSearch{of, std::async(std::launch::async, [pipeline, wanted, o, radius, fresh, dimension = dimension_, targets = mapTargets_] {
                    const auto led = [&](const StructureSystem::Located& l) { return targets.contains({dimension, l.x, l.z}); };
                    return pipeline->locate(wanted, o[0], o[1], o[2], radius, fresh ? std::function<bool(const StructureSystem::Located&)>(led) : nullptr);
                })});
            }
            if (mapsMayWait_) {
                mapWaits_ = true;
                return false;
            }
        }
    }
    if (!found) return false;
    if (fresh) mapTargets_.insert({dimension_, found->x, found->z});
    ensureMapColors();
    MapData map = createMap(found->x, found->z, std::clamp(m.value("zoom", 2), 0, 4), dimension_);
    map.unlimitedTracking = true;  // (ExplorationMapFunction: MapItem.create with unlimited tracking)
    std::string type = m.value("decoration", std::string("minecraft:mansion"));
    if (type.starts_with("minecraft:")) type.erase(0, 10);
    if (auto d = mapDecoration(map, type, found->x, found->z, 180.0)) map.targets.push_back(std::move(*d));
    const int id = nextMapId_++;
    maps_[id] = std::move(map);
    mapPreviews_.push_back({id, {}, {}});
    stack.components = editComponents(stack.components, {"map_id"}, "map_id", std::to_string(id));
    log::line("maps: explorer map #%d of %s at %d, %d\n", id, stack.type().name.c_str(), found->x, found->z);
    return true;
}

// (#water_on_map_outlines: the oceans, the rivers and the swamps) ponytail: by name, not the tag
static bool isWet(std::string_view b) { return b.find("ocean") != std::string_view::npos || b.find("river") != std::string_view::npos || b.ends_with("swamp"); }

void GameSession::paintMapPreviews(int points) {
    while (!mapPreviews_.empty() && points > 0) {
        MapPreview& p = mapPreviews_.front();
        const auto it = maps_.find(p.map);
        const worldgen::OverworldGenerator* generator = it != maps_.end() ? dims_[static_cast<std::size_t>(it->second.dimension)].generator.get() : nullptr;
        if (generator != nullptr) {
            MapData& map = it->second;
            const int scale = 1 << map.scale, left = map.centerX / scale - 64, top = map.centerZ / scale - 64, seaLevel = generator->seaLevel();
            if (mapsAside() && p.wet.empty()) {
                if (!p.made.valid()) {
                    nextThreadMakesChunks(0);
                    p.made = std::async(std::launch::async, [this, generator, scale, left, top, seaLevel] {
                        std::vector<bool> wet;
                        wet.reserve(128 * 128);
                        for (int at = 0; at < 128 * 128 && !mapWorkStops_; ++at) wet.push_back(isWet(generator->biomeNameAt((left + at % 128) * scale, seaLevel, (top + at / 128) * scale)));
                        return wet;
                    });
                }
                if (p.made.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
                p.wet = p.made.get();
            }
            for (; p.wet.size() < 128 * 128 && points > 0; --points) {
                const int at = static_cast<int>(p.wet.size());
                p.wet.push_back(isWet(generator->biomeNameAt((left + at % 128) * scale, seaLevel, (top + at / 128) * scale)));
            }
            if (p.wet.size() < 128 * 128) return;
            paintBiomePreview(map, [&](int x, int z) { return static_cast<bool>(p.wet[static_cast<std::size_t>((z / scale - top) * 128 + x / scale - left)]); });
        }
        mapPreviews_.erase(mapPreviews_.begin());
    }
}

std::vector<std::string> GameSession::mapTooltipLines(const ItemStack& stack) const {
    std::vector<std::string> out;
    for (const auto& line : mapTooltip(session::mapIdOf(stack), mapDataOf(stack), !stack.customName.empty(), advancedTooltips_)) {
        std::string text = services_.language.get(line[0]);
        for (std::size_t i = 1; i < line.size(); ++i) {
            if (const std::size_t at = text.find("%s"); at != std::string::npos) text.replace(at, 2, line[i]);
        }
        out.push_back(std::move(text));
    }
    return out;
}

// The picture of a map (MapRenderer.MapInstance): its pixels in their colours and its decorations (MapRenderer.render: each a quad of 8 x 8
// map pixels turned in sixteenths, a name under it in white on half-black at most 2/3 of a map pixel to the font's pixel). In the hand: its
// target, banners, frames and the player's marker when they are on it; in a frame (`framed`) only those shown on frames. With a name on it
// the picture is made 4 times finer so the letters can be read.
const Texture2D* GameSession::mapTexture(const ItemStack& stack, bool framed) {
    const int id = session::mapIdOf(stack);
    const auto it = mapAt(id);
    if (it == maps_.end()) return nullptr;
    MapData& map = it->second;
    std::vector<MapDecoration> decorations = savedDecorations(map);
    for (const LocalFrame& f : frames_) {  // (MapItemSavedData.tickCarriedBy for a framed map: "frame-<id>" at the frame's block, turned by its facing)
        if (session::mapIdOf(f.item) != id) continue;
        const int facing2d = f.face == kSouth ? 0 : f.face == kWest ? 1 : f.face == kNorth ? 2 : f.face == kEast ? 3 : -1;  // Direction.get2DDataValue
        if (auto d = mapDecoration(map, "frame", f.pos[0], f.pos[2], facing2d * 90.0)) decorations.push_back(std::move(*d));
    }
    if (map.dimension == dimension_) {
        if (auto d = playerDecoration(map, player_.x, player_.z, player_.yaw, rules().ceiling, dayTime_)) decorations.push_back(std::move(*d));
    }
    if (framed) std::erase_if(decorations, [](const MapDecoration& d) { return !shownOnFrame(d.type); });
    if (map.changed) {  // (both pictures of it are made again)
        mapPictures_[id * 2].stale = mapPictures_[id * 2 + 1].stale = true;
        map.changed = false;
    }
    MapPicture& picture = mapPictures_[id * 2 + (framed ? 1 : 0)];
    if (!picture.stale && picture.drawn == decorations && picture.texture.id() != 0) return &picture.texture;
    ensureMapColors();
    const int k = std::any_of(decorations.begin(), decorations.end(), [](const MapDecoration& d) { return !d.name.empty(); }) ? 4 : 1;
    const int size = 128 * k;
    Image image;
    image.width = image.height = size;
    image.rgba.assign(static_cast<std::size_t>(size) * size * 4, 0);
    const auto put = [&](int px, int py, const std::uint8_t* rgba) {
        if (px >= 0 && py >= 0 && px < size && py < size) std::copy_n(rgba, 4, &image.rgba[(static_cast<std::size_t>(py) * size + static_cast<std::size_t>(px)) * 4]);
    };
    for (int i = 0; i < 128 * 128; ++i) {
        if (map.colors[static_cast<std::size_t>(i)] / 4 == 0) continue;
        const std::uint32_t c = mapColors_.rgb(map.colors[static_cast<std::size_t>(i)]);
        const std::uint8_t rgba[4] = {static_cast<std::uint8_t>(c >> 16), static_cast<std::uint8_t>(c >> 8), static_cast<std::uint8_t>(c), 255};
        for (int dy = 0; dy < k; ++dy) {
            for (int dx = 0; dx < k; ++dx) put((i % 128) * k + dx, (i / 128) * k + dy, rgba);
        }
    }
    for (const MapDecoration& d : decorations) {
        auto sprite = mapSprites_.find(d.type);
        if (sprite == mapSprites_.end()) {
            Image loaded;
            if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/map/decorations/" + decorationAsset(d.type) + ".png"))) {
                if (auto decoded = decodePng(*bytes)) loaded = std::move(*decoded);
            }
            sprite = mapSprites_.emplace(d.type, std::move(loaded)).first;
        }
        const Image& s = sprite->second;
        // (MapRenderer: translate(x / 2 + 64, y / 2 + 64), rotate rot * 22.5, scale 4, translate(-0.125, 0.125), a quad of -1..1 whose corner
        // (-1, 1) takes the picture's top left: unturned its top row is to the south; back from each texel into the sprite)
        const double cx = (d.x / 2.0 + 64.0) * k, cy = (d.y / 2.0 + 64.0) * k, angle = d.rot * 22.5 * 3.14159265358979 / 180.0;
        const double ca = std::cos(angle), sa = std::sin(angle);
        for (int py = static_cast<int>(cy) - 6 * k; !s.empty() && py <= static_cast<int>(cy) + 6 * k; ++py) {
            for (int px = static_cast<int>(cx) - 6 * k; px <= static_cast<int>(cx) + 6 * k; ++px) {
                const double dx = (px + 0.5 - cx) / k, dy = (py + 0.5 - cy) / k;
                const double lx = dx * ca + dy * sa + 0.5, ly = -dx * sa + dy * ca - 0.5;
                const double u = lx / 8.0 + 0.5, v = 0.5 - ly / 8.0;
                if (u < 0.0 || v < 0.0 || u >= 1.0 || v >= 1.0) continue;
                const std::size_t from = (static_cast<std::size_t>(v * s.height) * static_cast<std::size_t>(s.width) + static_cast<std::size_t>(u * s.width)) * 4;
                if (s.rgba[from + 3] >= 128) put(px, py, &s.rgba[from]);
            }
        }
        if (d.name.empty()) continue;
        if (fontSheet_.empty()) {
            if (const auto bytes = models_.resources().readBytes(ResourceLocation("minecraft", "textures/font/ascii.png"))) {
                if (auto decoded = decodePng(*bytes)) fontSheet_ = std::move(*decoded);
            }
        }
        // (the name: translate(x / 2 + 64 - width * q / 2, y / 2 + 64 + 4), scale q = clamp(25 / width, 0, 2/3); its background (the font's
        // 0x80000000) from a pixel left of it and above to one right and the line's 9 down) ponytail: only the characters of font/ascii
        const Font& font = services_.font;
        const int width = std::max(1, font.width(d.name));
        const double q = std::clamp(25.0 / width, 0.0, 6.0 / 9.0) * k;
        const double left = (d.x / 2.0 + 64.0) * k - width * q / 2.0, top = (d.y / 2.0 + 64.0 + 4.0) * k;
        for (int py = static_cast<int>(top - q); py < static_cast<int>(top + 9 * q); ++py) {
            for (int px = static_cast<int>(left - q); px < static_cast<int>(left + (width + 1) * q); ++px) {
                if (px < 0 || py < 0 || px >= size || py >= size) continue;
                std::uint8_t* p = &image.rgba[(static_cast<std::size_t>(py) * size + static_cast<std::size_t>(px)) * 4];
                for (int c = 0; c < 3; ++c) p[c] = static_cast<std::uint8_t>(p[c] / 2);
                p[3] = static_cast<std::uint8_t>(p[3] + (255 - p[3]) / 2);
            }
        }
        double pen = 0.0;
        for (const char32_t cp : decodeUtf8(d.name)) {
            const Glyph& g = font.glyph(cp);
            if (g.sheet != nullptr && *g.sheet == "font/ascii" && !fontSheet_.empty()) {
                const int u0 = static_cast<int>(g.u0 * fontSheet_.width + 0.5f), v0 = static_cast<int>(g.v0 * fontSheet_.height + 0.5f);
                const int u1 = static_cast<int>(g.u1 * fontSheet_.width + 0.5f), v1 = static_cast<int>(g.v1 * fontSheet_.height + 0.5f);
                const double gx = left + (pen + g.x0) * q, gy = top + g.y0 * q;
                const double sx = (g.x1 - g.x0) * q / std::max(1, u1 - u0), sy = (g.y1 - g.y0) * q / std::max(1, v1 - v0);
                for (int py = static_cast<int>(gy); py < static_cast<int>(gy + (v1 - v0) * sy + 0.5); ++py) {
                    for (int px = static_cast<int>(gx); px < static_cast<int>(gx + (u1 - u0) * sx + 0.5); ++px) {
                        const int tu = u0 + static_cast<int>((px + 0.5 - gx) / sx), tv = v0 + static_cast<int>((py + 0.5 - gy) / sy);
                        if (tu < u0 || tv < v0 || tu >= u1 || tv >= v1) continue;
                        static constexpr std::uint8_t kWhite[4] = {255, 255, 255, 255};
                        if (fontSheet_.rgba[(static_cast<std::size_t>(tv) * fontSheet_.width + static_cast<std::size_t>(tu)) * 4 + 3] >= 128) put(px, py, kWhite);
                    }
                }
            }
            pen += g.advance;
        }
    }
    if (picture.texture.id() == 0 || picture.texture.width() != size) picture.texture = Texture2D(image, FilterMode::Nearest);
    else picture.texture.upload(0, 0, image);
    picture.drawn = std::move(decorations);
    picture.stale = false;
    return picture.texture.id() == 0 ? nullptr : &picture.texture;
}

std::map<int, MapData>::iterator GameSession::mapAt(int id) const {
    auto it = maps_.find(id);
    if (it != maps_.end() || !info_.fromGame || id < 0 || !mapsMissing_.insert(id).second) return it;
    if (const auto theirs = readGameMap(savePath_.parent_path(), id)) it = maps_.emplace(id, MapData::fromNbt(*theirs)).first;
    return it;
}

const MapData* GameSession::mapDataOf(const ItemStack& stack) const {
    const auto it = mapAt(session::mapIdOf(stack));
    return it == maps_.end() ? nullptr : &it->second;
}

// CartographyTableMenu.setupResultSlot and MapItem.onCraftedBy: paper makes a new, empty map a scale further out (MapItemSavedData.scaled), a glass
// pane a locked copy (locked) under the next map number; an empty map two of the same map. The new map is only kept when the result is taken.
ItemStack GameSession::cartographyResult(const ItemStack& map, const ItemStack& additional) {
    pendingMap_.reset();
    const MapData* data = mapDataOf(map);
    if (data == nullptr) return {};
    const std::string& extra = additional.type().name;
    ItemStack out = map;
    if (extra == "map") {
        out.count = 2;
        return out;
    }
    MapData made;
    if (extra == "paper" && !data->locked && data->scale < 4) {
        made = createMap(data->centerX, data->centerZ, data->scale + 1, data->dimension);
        made.unlimitedTracking = data->unlimitedTracking;
    } else if (extra == "glass_pane" && !data->locked) {
        made = *data;
        made.locked = true;
    } else {
        return {};
    }
    out.count = 1;
    out.components = editComponents(out.components, {"map_id"}, "map_id", std::to_string(nextMapId_));
    pendingMap_ = std::make_pair(nextMapId_, made);
    return out;
}

NbtTag GameSession::mapsToNbt() const {
    NbtTag t = NbtTag::compound();
    t.put("next", NbtTag::ofInteger(NbtTag::Type::Int, nextMapId_));
    std::vector<NbtTag> list;
    for (const auto& [id, map] : maps_) {
        NbtTag m = map.toNbt();
        m.put("id", NbtTag::ofInteger(NbtTag::Type::Int, id));
        list.push_back(std::move(m));
    }
    t.put("maps", NbtTag::ofList(std::move(list)));
    std::vector<NbtTag> targets;
    for (const auto& target : mapTargets_) {
        for (const int v : target) targets.push_back(NbtTag::ofInteger(NbtTag::Type::Int, v));
    }
    if (!targets.empty()) t.put("targets", NbtTag::ofList(std::move(targets)));
    return t;
}

void GameSession::mapsFromNbt(const NbtTag& t) {
    maps_.clear();
    mapPictures_.clear();
    nextMapId_ = static_cast<int>(t.getInt("next"));
    if (const NbtTag* list = t.get("maps"); list != nullptr) {
        for (const NbtTag& m : list->items) maps_[static_cast<int>(m.getInt("id"))] = MapData::fromNbt(m);
    }
    mapTargets_.clear();
    if (const NbtTag* list = t.get("targets"); list != nullptr) {
        for (std::size_t i = 0; i + 2 < list->items.size(); i += 3)
            mapTargets_.insert({static_cast<int>(list->items[i].integer), static_cast<int>(list->items[i + 1].integer), static_cast<int>(list->items[i + 2].integer)});
    }
}

}  // namespace falcon
