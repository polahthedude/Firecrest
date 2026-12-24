#include "falcon/world/maps.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace falcon {
namespace {

constexpr std::uint8_t kWater = 12, kLava = 4, kDirt = 10, kStone = 11;

// The top of a column, WORLD_SURFACE's height (the highest block that is not air, plus one); kMinY when nothing is there.
int surfaceY(const Chunk& chunk, const BlockRegistry& registry, int lx, int lz) {
    for (int s = kSectionCount - 1; s >= 0; --s) {
        const SectionPtr& section = chunk.sections[static_cast<std::size_t>(s)];
        if (!section || (section->isUniform() && registry.isAir(section->uniform))) continue;
        for (int y = 15; y >= 0; --y) {
            if (!registry.isAir(section->at(lx, y, lz))) return kMinY + s * 16 + y + 1;
        }
    }
    return kMinY;
}

}  // namespace

bool MapColors::load(const std::filesystem::path& dir, const BlockRegistry& registry) {
    registry_ = &registry;
    std::ifstream in(dir / "map-colors.txt");
    if (!in) return false;
    std::vector<std::uint8_t> perBlock(registry.blocks().size(), 0);
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("colors ", 0) == 0) {
            std::istringstream words(line.substr(7));
            std::string hex;
            for (std::size_t i = 0; i < 64 && words >> hex; ++i) colors_[i] = static_cast<std::uint32_t>(std::stoul(hex, nullptr, 16));
            continue;
        }
        const std::size_t space = line.rfind(' ');
        if (space == std::string::npos) continue;
        const auto id = static_cast<std::uint8_t>(std::atoi(line.c_str() + space + 1) & 63);
        const std::string name = line.substr(0, space);
        if (name.find('[') == std::string::npos) {
            if (const auto block = registry.findBlock(name)) perBlock[static_cast<std::size_t>(*block)] = id;
        } else if (const auto state = registry.parse(name)) {
            perState_[static_cast<std::uint32_t>(*state)] = id;
        }
    }
    perBlock_ = std::move(perBlock);
    return true;
}

std::uint8_t MapColors::of(Block state) const {
    if (perBlock_.empty()) return 0;
    if (!perState_.empty()) {
        if (const auto it = perState_.find(static_cast<std::uint32_t>(state)); it != perState_.end()) return it->second;
    }
    const std::size_t block = static_cast<std::size_t>(registry_->state(state).block);
    return block < perBlock_.size() ? perBlock_[block] : 0;
}

std::uint32_t MapColors::rgb(std::uint8_t packed) const {
    static constexpr int kModifiers[4] = {180, 220, 255, 135};  // MapColor.Brightness LOW, NORMAL, HIGH, LOWEST
    if (packed / 4 == 0) return 0;
    const std::uint32_t c = colors_[packed / 4];
    const int m = kModifiers[packed & 3];
    const std::uint32_t r = ((c >> 16) & 255) * m / 255, g = ((c >> 8) & 255) * m / 255, b = (c & 255) * m / 255;
    return r << 16 | g << 8 | b;
}

NbtTag MapData::toNbt() const {
    NbtTag t = NbtTag::compound();
    t.put("xCenter", NbtTag::ofInteger(NbtTag::Type::Int, centerX)).put("zCenter", NbtTag::ofInteger(NbtTag::Type::Int, centerZ));
    t.put("scale", NbtTag::ofInteger(NbtTag::Type::Byte, scale)).put("dimension", NbtTag::ofInteger(NbtTag::Type::Int, dimension)).put("locked", NbtTag::ofBool(locked)).put("unlimitedTracking", NbtTag::ofBool(unlimitedTracking));
    NbtTag pixels;
    pixels.type = NbtTag::Type::ByteArray;
    pixels.numbers.assign(colors.begin(), colors.end());
    t.put("colors", std::move(pixels));
    const auto integer = [](int v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); };
    std::vector<NbtTag> list;
    for (const MapBanner& b : banners) {
        NbtTag e = NbtTag::compound();
        e.put("x", integer(b.pos[0])).put("y", integer(b.pos[1])).put("z", integer(b.pos[2])).put("color", NbtTag::ofString(b.color)).put("name", NbtTag::ofString(b.name));
        list.push_back(std::move(e));
    }
    if (!list.empty()) t.put("banners", NbtTag::ofList(std::move(list)));
    list.clear();
    for (const MapDecoration& d : targets) {
        NbtTag e = NbtTag::compound();
        e.put("type", NbtTag::ofString(d.type)).put("x", integer(d.x)).put("y", integer(d.y)).put("rot", integer(d.rot));
        list.push_back(std::move(e));
    }
    if (!list.empty()) t.put("targets", NbtTag::ofList(std::move(list)));
    return t;
}

MapData MapData::fromNbt(const NbtTag& t) {
    MapData m;
    m.centerX = static_cast<int>(t.getInt("xCenter"));
    m.centerZ = static_cast<int>(t.getInt("zCenter"));
    m.scale = std::clamp(static_cast<int>(t.getInt("scale")), 0, 4);
    m.dimension = static_cast<int>(t.getInt("dimension"));
    m.locked = t.getInt("locked") != 0;
    m.unlimitedTracking = t.getInt("unlimitedTracking") != 0;
    if (const NbtTag* c = t.get("colors"); c != nullptr && c->numbers.size() == m.colors.size()) {
        for (std::size_t i = 0; i < m.colors.size(); ++i) m.colors[i] = static_cast<std::uint8_t>(c->numbers[i]);
    }
    const auto integer = [](const NbtTag& e, const char* key) { return static_cast<int>(e.getInt(key)); };
    if (const NbtTag* list = t.get("banners")) {
        for (const NbtTag& e : list->items) m.banners.push_back({{integer(e, "x"), integer(e, "y"), integer(e, "z")}, e.getString("color", "white"), e.getString("name")});
    }
    if (const NbtTag* list = t.get("targets")) {
        for (const NbtTag& e : list->items) m.targets.push_back({e.getString("type"), integer(e, "x"), integer(e, "y"), integer(e, "rot"), {}});
    }
    return m;
}

// MapItemSavedData.clampMapCoordinate: a pixel within the map, or the edge (-128 or 127) for one beyond it.
static int clampedMapPixel(float v) { return v <= -63.0f ? -128 : v >= 63.0f ? 127 : static_cast<int>(static_cast<double>(v * 2.0f) + 0.5); }

std::optional<MapDecoration> mapDecoration(const MapData& map, const std::string& type, double x, double z, double rotation, std::string name) {
    const float scale = static_cast<float>(1 << map.scale);
    const float f = static_cast<float>(x - map.centerX) / scale, g = static_cast<float>(z - map.centerZ) / scale;
    const bool inside = f >= -63.0f && g >= -63.0f && f <= 63.0f && g <= 63.0f;
    // (calculateDecorationLocationAndType: off the map, only the unlimited-tracking maps keep the others at the edge; the player never)
    if (!inside && (!map.unlimitedTracking || type == "player")) return std::nullopt;
    const double d = rotation < 0.0 ? rotation - 8.0 : rotation + 8.0;
    return MapDecoration{type, clampedMapPixel(f), clampedMapPixel(g), static_cast<int>(d * 16.0 / 360.0) & 15, std::move(name)};
}

bool toggleBanner(MapData& map, const MapBanner& banner) {
    const double scale = 1 << map.scale;
    const double f = (banner.pos[0] + 0.5 - map.centerX) / scale, g = (banner.pos[2] + 0.5 - map.centerZ) / scale;
    if (f < -63.0 || g < -63.0 || f > 63.0 || g > 63.0) return false;
    if (std::erase(map.banners, banner) > 0) return true;
    std::erase_if(map.banners, [&](const MapBanner& b) { return b.pos == banner.pos; });  // (a changed banner: its marker is renewed)
    if (map.banners.size() >= 256) return false;  // (MAX_BANNER_MARKERS)
    map.banners.push_back(banner);
    return true;
}

void checkBanners(MapData& map, const std::function<std::optional<MapBanner>(const std::array<int, 3>&)>& current) {
    std::erase_if(map.banners, [&](const MapBanner& b) { return current(b.pos) != b; });
}

std::optional<MapDecoration> playerDecoration(const MapData& map, double x, double z, double yaw, bool nether, long long dayTime) {
    if (auto d = mapDecoration(map, "player", x, z, yaw)) {
        if (nether) {  // (in the Nether the arrow spins)
            const int k = static_cast<int>(dayTime / 10);
            d->rot = static_cast<int>((static_cast<unsigned int>(k) * static_cast<unsigned int>(k) * 34187121u + static_cast<unsigned int>(k) * 121u) >> 15 & 15u);
        }
        return d;
    }
    const float scale = static_cast<float>(1 << map.scale);
    const float f = static_cast<float>(x - map.centerX) / scale, g = static_cast<float>(z - map.centerZ) / scale;
    const bool near = std::abs(f) < 320.0f && std::abs(g) < 320.0f;  // (decorationTypeForPlayerOutsideMap)
    if (!near && !map.unlimitedTracking) return std::nullopt;
    return MapDecoration{near ? "player_off_map" : "player_off_limits", clampedMapPixel(f), clampedMapPixel(g), 0, {}};
}

std::vector<MapDecoration> savedDecorations(const MapData& map) {
    std::vector<MapDecoration> out = map.targets;
    for (const MapBanner& b : map.banners) {
        if (auto d = mapDecoration(map, "banner_" + b.color, b.pos[0] + 0.5, b.pos[2] + 0.5, 180.0, b.name)) out.push_back(std::move(*d));
    }
    return out;
}

std::string decorationAsset(std::string_view type) {
    static constexpr std::pair<std::string_view, std::string_view> kRenamed[] = {
        {"mansion", "woodland_mansion"},       {"monument", "ocean_monument"},      {"village_desert", "desert_village"}, {"village_plains", "plains_village"},
        {"village_savanna", "savanna_village"}, {"village_snowy", "snowy_village"}, {"village_taiga", "taiga_village"},  {"ocean_ruin_warm", "warm_ocean_ruins"},
    };
    if (type.starts_with("minecraft:")) type.remove_prefix(10);
    for (const auto& [from, to] : kRenamed) {
        if (type == from) return std::string(to);
    }
    if (type.starts_with("banner_")) return std::string(type.substr(7)) + "_banner";
    return std::string(type);
}

bool shownOnFrame(std::string_view type) {
    return type != "player" && type != "player_off_map" && type != "player_off_limits" && type != "red_marker" && type != "blue_marker";
}

void paintBiomePreview(MapData& map, const std::function<bool(int x, int z)>& watery) {
    constexpr std::uint8_t kOrange = 15, kBrown = 26, kLow = 0, kNormal = 1, kHigh = 2, kLowest = 3;
    const int scale = 1 << map.scale;
    const int left = map.centerX / scale - 64, top = map.centerZ / scale - 64;
    std::vector<bool> wet(128 * 128);
    for (int z = 0; z < 128; ++z) {
        for (int x = 0; x < 128; ++x) wet[static_cast<std::size_t>(z * 128 + x)] = watery((left + x) * scale, (top + z) * scale);
    }
    const auto at = [&](int x, int z) { return static_cast<bool>(wet[static_cast<std::size_t>(z * 128 + x)]); };
    for (int x = 1; x < 127; ++x) {
        for (int z = 1; z < 127; ++z) {
            int around = 0;
            for (int dx = -1; dx <= 1; ++dx) {
                for (int dz = -1; dz <= 1; ++dz) around += (dx != 0 || dz != 0) && at(x + dx, z + dz) ? 1 : 0;
            }
            std::uint8_t color = 0, brightness = kLowest;
            if (at(x, z)) {
                color = kOrange;
                if (around > 7 && z % 2 == 0) {
                    switch ((x + static_cast<int>(std::sin(static_cast<float>(z)) * 7.0f)) / 8 % 5) {
                        case 0: case 4: brightness = kLow; break;
                        case 1: case 3: brightness = kNormal; break;
                        case 2: brightness = kHigh; break;
                        default: break;
                    }
                } else if (around > 7) {
                    color = 0;
                } else if (around > 5) {
                    brightness = kNormal;
                } else if (around > 1) {
                    brightness = kLow;
                }
            } else if (around > 0) {
                color = kBrown;
                brightness = around > 3 ? kNormal : kLowest;
            }
            std::uint8_t& pixel = map.colors[static_cast<std::size_t>(x + z * 128)];
            if (color != 0 && pixel == 0) pixel = static_cast<std::uint8_t>(color * 4 + brightness);
        }
    }
    map.changed = true;
}

std::vector<std::vector<std::string>> mapTooltip(int id, const MapData* data, bool customName, bool advanced) {
    if (id < 0) return {};
    if (data == nullptr) return {{"filled_map.unknown"}};
    std::vector<std::vector<std::string>> lines;
    if (!customName) lines.push_back({"filled_map.id", std::to_string(id)});
    if (data->locked) lines.push_back({"filled_map.locked"});
    if (advanced) {
        lines.push_back({"filled_map.scale", std::to_string(1 << data->scale)});
        lines.push_back({"filled_map.level", std::to_string(data->scale), "4"});
    }
    return lines;
}

MapData createMap(int x, int z, int scale, int dimension) {
    MapData m;
    const int size = 128 * (1 << scale);
    const int gx = static_cast<int>(std::floor((x + 64.0) / size)), gz = static_cast<int>(std::floor((z + 64.0) / size));
    m.centerX = gx * size + size / 2 - 64;
    m.centerZ = gz * size + size / 2 - 64;
    m.scale = scale;
    m.dimension = dimension;
    return m;
}

void updateMap(MapData& map, const Level& level, const BlockRegistry& registry, const MapColors& colors, double px, double pz, bool hasCeiling) {
    if (map.locked) return;
    const int scale = 1 << map.scale;
    const int cx = map.centerX, cz = map.centerZ;
    const int l = static_cast<int>(std::floor(px - cx)) / scale + 64;
    const int m = static_cast<int>(std::floor(pz - cz)) / scale + 64;
    int n = 128 / scale;
    if (hasCeiling) n /= 2;
    ++map.step;
    bool consecutive = false;
    for (int o = l - n + 1; o < l + n; ++o) {
        if ((o & 15) != (map.step & 15) && !consecutive) continue;
        consecutive = false;
        double previousHeight = 0.0;
        for (int p = m - n - 1; p < m + n; ++p) {
            if (o < 0 || p < -1 || o >= 128 || p >= 128) continue;
            const int d2 = (o - l) * (o - l) + (p - m) * (p - m);
            const bool ditherBlack = d2 > (n - 2) * (n - 2);
            const int minX = (cx / scale + o - 64) * scale, minZ = (cz / scale + p - 64) * scale;
            const Chunk* chunk = level.chunk({chunkOf(minX), chunkOf(minZ)});
            if (chunk == nullptr) continue;
            std::array<std::pair<std::uint8_t, int>, 16> counts{};  // (colour, count) in the order first seen (Multisets.copyHighestCountFirst: the first on a tie)
            int kinds = 0;
            const auto add = [&](std::uint8_t c, int k) {
                for (int i = 0; i < kinds; ++i) {
                    if (counts[static_cast<std::size_t>(i)].first == c) {
                        counts[static_cast<std::size_t>(i)].second += k;
                        return;
                    }
                }
                if (kinds < 16) counts[static_cast<std::size_t>(kinds++)] = {c, k};
            };
            int waterDepth = 0;
            double height = 0.0;
            if (hasCeiling) {
                std::uint32_t noise = static_cast<std::uint32_t>(minX) + static_cast<std::uint32_t>(minZ) * 231871u;  // (Java's int arithmetic: it wraps)
                noise = noise * noise * 31287121u + noise * 11u;
                if ((static_cast<std::int32_t>(noise) >> 20 & 1) == 0) add(kDirt, 10);
                else add(kStone, 100);
                height = 100.0;
            } else {
                for (int dx = 0; dx < scale; ++dx) {
                    for (int dz = 0; dz < scale; ++dz) {
                        const int x = minX + dx, z = minZ + dz;
                        const Chunk* c = level.chunk({chunkOf(x), chunkOf(z)});
                        int y = c != nullptr ? surfaceY(*c, registry, x & 15, z & 15) : kMinY;
                        std::uint8_t color = kStone;  // (nothing there: bedrock's)
                        if (y > kMinY && c != nullptr) {
                            Block state = Block::Air;
                            do {
                                --y;
                                state = c->at(x & 15, y, z & 15);
                                color = colors.of(state);
                            } while (color == 0 && y > kMinY);
                            const StateInfo& info = registry.state(state);
                            const bool fluid = info.has(kStateWater) || info.has(kStateLava);
                            if (y > kMinY && fluid) {
                                int below = y - 1;
                                for (;;) {
                                    const StateInfo& under = registry.state(c->at(x & 15, below--, z & 15));
                                    ++waterDepth;
                                    if (below <= kMinY || !(under.has(kStateWater) || under.has(kStateLava))) break;
                                }
                                if (!info.has(kStateFullCollision)) color = info.has(kStateLava) ? kLava : kWater;  // (getCorrectStateForFluidBlock)
                            }
                        }
                        height += static_cast<double>(y) / static_cast<double>(scale * scale);
                        add(color, 1);
                    }
                }
            }
            waterDepth /= scale * scale;
            std::uint8_t best = 0;
            int bestCount = -1;
            for (int i = 0; i < kinds; ++i) {
                if (counts[static_cast<std::size_t>(i)].second > bestCount) best = counts[static_cast<std::size_t>(i)].first, bestCount = counts[static_cast<std::size_t>(i)].second;
            }
            const double parity = static_cast<double>((o + p) & 1);
            int brightness = 1;
            if (best == kWater) {
                const double f = waterDepth * 0.1 + parity * 0.2;
                brightness = f < 0.5 ? 2 : f > 0.9 ? 0 : 1;
            } else {
                const double f = (height - previousHeight) * 4.0 / static_cast<double>(scale + 4) + (parity - 0.5) * 0.4;
                brightness = f > 0.6 ? 2 : f < -0.6 ? 0 : 1;
            }
            previousHeight = height;
            if (p >= 0 && d2 < n * n && (!ditherBlack || ((o + p) & 1) != 0)) {
                const auto packed = static_cast<std::uint8_t>(best * 4 + brightness);
                std::uint8_t& pixel = map.colors[static_cast<std::size_t>(o + p * 128)];
                if (pixel != packed) {
                    pixel = packed;
                    map.changed = true;
                    consecutive = true;
                }
            }
        }
    }
}

}  // namespace falcon
