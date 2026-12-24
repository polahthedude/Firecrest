#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// Maps (MapItem, MapItemSavedData, MapColor): what a filled map shows and how it is made. A pixel is a map colour (0..63) times 4 plus a
// brightness (0 low, 1 normal, 2 high, 3 lowest); 0 is nothing (transparent).

namespace falcon {

// Every block state's MapColor id (the game keeps them in code: tools/worldgen_truth/MapColors.java writes them into the game data folder as
// map-colors.txt) and the 64 colours.
class MapColors {
public:
    // Reads <dir>/map-colors.txt; false (and every block colourless) when it is not there.
    bool load(const std::filesystem::path& dir, const BlockRegistry& registry);
    [[nodiscard]] bool loaded() const { return !perBlock_.empty(); }
    [[nodiscard]] std::uint8_t of(Block state) const;  // the MapColor id (0: NONE)
    // MapColor.getColorFromPackedId: the RGB of a pixel (0xRRGGBB); 0 for an empty one.
    [[nodiscard]] std::uint32_t rgb(std::uint8_t packed) const;

private:
    const BlockRegistry* registry_ = nullptr;
    std::array<std::uint32_t, 64> colors_{};
    std::vector<std::uint8_t> perBlock_;                 // by block index
    std::unordered_map<std::uint32_t, std::uint8_t> perState_;  // states whose colour is not their block's
};

// A banner a map marks (MapBanner): where it stands, its colour ("red"), its custom name ("" for none).
struct MapBanner {
    std::array<int, 3> pos{};
    std::string color = "white", name;
    bool operator==(const MapBanner&) const = default;
};

// A decoration in map space (MapDecoration): its type ("player", "frame", "banner_red", "mansion", "red_x" ...), where it is in half map
// pixels (-128..127 across the map, 0 the middle), its turn in sixteenths, the name drawn under it ("" for none).
struct MapDecoration {
    std::string type;
    int x = 0, y = 0, rot = 0;
    std::string name;
    bool operator==(const MapDecoration&) const = default;
};

// MapItemSavedData: where a map is centred, its scale (a pixel is 2^scale blocks), its dimension, whether it is locked, its 128 x 128 pixels.
struct MapData {
    int centerX = 0, centerZ = 0;
    int scale = 0;
    int dimension = 0;
    bool locked = false;
    bool unlimitedTracking = false;  // MapItemSavedData.unlimitedTracking: explorer maps keep the markers off the map at its edge
    std::array<std::uint8_t, 128 * 128> colors{};
    std::vector<MapBanner> banners;          // the banners it marks (bannerMarkers)
    std::vector<MapDecoration> targets;      // an explorer map's target ("+" of the item's map_decorations, kept here)
    int step = 0;          // the holder's sweep step (MapItemSavedData.HoldingPlayer.step); not saved
    bool changed = true;   // a pixel changed since the picture was last made; not saved
    [[nodiscard]] NbtTag toNbt() const;
    static MapData fromNbt(const NbtTag& tag);
};

// MapItemSavedData.createFresh: the map of scale `scale` whose grid square holds (x, z).
[[nodiscard]] MapData createMap(int x, int z, int scale, int dimension);

// MapItemSavedData.addDecoration (calculateDecorationLocationAndType, calculateRotation): the decoration of `type` for world position (x, z)
// turned `rotation` degrees; none when it is off the map (more than 63 map pixels from the middle).
[[nodiscard]] std::optional<MapDecoration> mapDecoration(const MapData& map, const std::string& type, double x, double z, double rotation, std::string name = {});
// The player's marker (MapItemSavedData.calculateDecorationLocationAndType): on the map their arrow (spinning in the Nether by the day time), off
// it within 320 map pixels the small dot at the edge, further the "player_off_limits" dot at the edge when the map has unlimited tracking, else none.
[[nodiscard]] std::optional<MapDecoration> playerDecoration(const MapData& map, double x, double z, double yaw, bool nether, long long dayTime);
// MapItemSavedData.toggleBanner: a banner on the map that it marks as it stands loses its marker, any other gets one (turned 180, its name);
// false when the banner is off the map.
bool toggleBanner(MapData& map, const MapBanner& banner);
// MapItemSavedData.checkBanners: the markers whose banner is gone or changed (`current` reads the banner standing at a place, if any) go.
void checkBanners(MapData& map, const std::function<std::optional<MapBanner>(const std::array<int, 3>&)>& current);
// The decorations the map's own data gives, in drawing order: its target, then its banners.
[[nodiscard]] std::vector<MapDecoration> savedDecorations(const MapData& map);
// MapDecorationType's asset: the picture under textures/map/decorations/ ("mansion" -> "woodland_mansion", "banner_red" -> "red_banner").
[[nodiscard]] std::string decorationAsset(std::string_view type);
// MapDecorationType.showOnItemFrame: false for the players' arrows and the red and blue markers.
[[nodiscard]] bool shownOnFrame(std::string_view type);
// MapItem.renderBiomePreviewMap (explorer maps): `watery` says whether the biome at block (x, z) is one of #water_on_map_outlines; water is
// drawn as orange stripes and shores, the land beside it brown; the rest is left blank.
void paintBiomePreview(MapData& map, const std::function<bool(int x, int z)>& watery);
// MapId.addToTooltip: the tooltip lines of map `id` (`data` null: not known), each a translation key and its arguments: "Unknown Map", or
// "ID #n" (not on a renamed map), "Locked", and with advanced tooltips the scale and level.
[[nodiscard]] std::vector<std::vector<std::string>> mapTooltip(int id, const MapData* data, bool customName, bool advanced);
// Whether an item is a map that carries a map id (the filled map and the explorer maps, "woodland_mansion_map" ...), not the empty map.
[[nodiscard]] inline bool isFilledMapItem(std::string_view name) { return name == "filled_map" || (name.size() > 4 && name.ends_with("_map")); }

// MapItem.update: the holder at (px, pz) paints the sixteenth of the columns round them that this step's turn falls on (the whole map within
// reach as they walk), each pixel the commonest colour of its square's tops, shaded by the height against the pixel north of it (water by its
// depth), with the dithered edge; under a ceiling (the Nether) dirt and stone noise. `level` gives the blocks; unloaded squares stay as they were.
void updateMap(MapData& map, const Level& level, const BlockRegistry& registry, const MapColors& colors, double px, double pz, bool hasCeiling);

}  // namespace falcon
