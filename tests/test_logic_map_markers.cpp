// Map markers and explorer maps (world/maps.hpp): decorations, banner markers, the biome preview, the tooltip lines, the save; the bed's
// lying pose (world/player.hpp bedFacing).
#include "falcon/world/maps.hpp"
#include "falcon/world/player.hpp"
#include "test_logic.hpp"

using namespace falcon;

// The player off the map: the edge dot "player_off_map" within 320 map pixels; past that "player_off_limits" only on an unlimited map (the
// other markers too, at the edge, on such a map alone).
void testOffMapMarkers() {
    MapData map = createMap(0, 0, 0, 0);
    const auto near = playerDecoration(map, 200.0, 0.0, 0.0, false, 0);
    LCHECK(near && near->type == "player_off_map" && near->x == 127 && near->y == 0);
    LCHECK(!playerDecoration(map, 400.0, 0.0, 0.0, false, 0));
    LCHECK(!mapDecoration(map, "frame", 100.0, 0.0, 0.0));
    map.unlimitedTracking = true;
    const auto far = playerDecoration(map, 400.0, -400.0, 0.0, false, 0);
    LCHECK(far && far->type == "player_off_limits" && far->x == 127 && far->y == -128);
    LCHECK(mapDecoration(map, "frame", 100.0, 0.0, 0.0) && mapDecoration(map, "frame", 100.0, 0.0, 0.0)->x == 127);
    LCHECK(MapData::fromNbt(map.toNbt()).unlimitedTracking);
}

void testMapMarkers() {
    testOffMapMarkers();
    const MapData map = createMap(0, 0, 0, 0);  // (centred on 0, 0)
    LCHECK(map.centerX == 0 && map.centerZ == 0);
    // addDecoration: half map pixels, truncated toward zero after + 0.5; the turn in sixteenths; nothing off the map.
    const auto banner = mapDecoration(map, "banner_red", 10.5, -4.5, 180.0);
    LCHECK(banner && banner->x == 21 && banner->y == -8 && banner->rot == 8);
    const auto west = mapDecoration(map, "player", 0.0, 0.0, -90.0);
    LCHECK(west && west->rot == 12);
    LCHECK(!mapDecoration(map, "frame", 64.5, 0.0, 0.0));
    LCHECK(mapDecoration(map, "frame", 63.0, -63.0, 0.0).has_value());

    // toggleBanner: marked, unmarked, a changed banner renewed, one off the map refused.
    MapData m = map;
    const MapBanner red{{10, 64, -5}, "red", "Home"};
    LCHECK(toggleBanner(m, red) && m.banners.size() == 1);
    LCHECK(toggleBanner(m, red) && m.banners.empty());
    toggleBanner(m, red);
    MapBanner blue = red;
    blue.color = "blue";
    LCHECK(toggleBanner(m, blue) && m.banners.size() == 1 && m.banners[0].color == "blue");
    LCHECK(!toggleBanner(m, MapBanner{{200, 64, 0}, "red", ""}));
    const auto shown = savedDecorations(m);
    LCHECK(shown.size() == 1 && shown[0].type == "banner_blue" && shown[0].name == "Home" && shown[0].rot == 8);
    // checkBanners: the marker of a banner that is gone (or changed) goes.
    checkBanners(m, [&](const std::array<int, 3>&) -> std::optional<MapBanner> { return blue; });
    LCHECK(m.banners.size() == 1);
    checkBanners(m, [](const std::array<int, 3>&) -> std::optional<MapBanner> { return std::nullopt; });
    LCHECK(m.banners.empty());

    // The save keeps banners and an explorer map's target.
    toggleBanner(m, red);
    m.targets.push_back({"mansion", 0, 0, 8, {}});
    const MapData back = MapData::fromNbt(m.toNbt());
    LCHECK(back.banners == m.banners && back.targets == m.targets);

    // The decoration pictures and which show in a frame.
    LCHECK(decorationAsset("mansion") == "woodland_mansion" && decorationAsset("minecraft:monument") == "ocean_monument");
    LCHECK(decorationAsset("banner_light_blue") == "light_blue_banner" && decorationAsset("trial_chambers") == "trial_chambers");
    LCHECK(!shownOnFrame("player") && shownOnFrame("frame") && shownOnFrame("banner_red") && shownOnFrame("red_x"));
    LCHECK(isFilledMapItem("filled_map") && isFilledMapItem("woodland_mansion_map") && !isFilledMapItem("map"));

    // renderBiomePreviewMap: water west of x = 0. Deep water is striped (even rows) or blank (odd rows); its edge is low orange, the shore
    // beside it brown; land further off stays blank.
    MapData preview = createMap(0, 0, 0, 0);
    paintBiomePreview(preview, [](int x, int) { return x < 0; });
    const auto pixel = [&](int x, int z) { return preview.colors[static_cast<std::size_t>(x + z * 128)]; };
    LCHECK(pixel(10, 10) / 4 == 15);
    LCHECK(pixel(10, 11) == 0);
    LCHECK(pixel(63, 20) == 15 * 4 + 0);
    LCHECK(pixel(64, 20) == 26 * 4 + 3);
    LCHECK(pixel(100, 20) == 0);
    std::fill(preview.colors.begin(), preview.colors.end(), static_cast<std::uint8_t>(7));  // (it comes a few seconds after the map: land walked by then stays)
    paintBiomePreview(preview, [](int x, int) { return x < 0; });
    LCHECK(pixel(10, 10) == 7);

    // MapId.addToTooltip.
    LCHECK(mapTooltip(-1, nullptr, false, false).empty());
    LCHECK((mapTooltip(3, nullptr, false, false) == std::vector<std::vector<std::string>>{{"filled_map.unknown"}}));
    MapData locked = createMap(0, 0, 2, 0);
    locked.locked = true;
    const auto lines = mapTooltip(7, &locked, false, true);
    LCHECK((lines.size() == 4 && lines[0] == std::vector<std::string>{"filled_map.id", "7"} && lines[1][0] == "filled_map.locked"));
    LCHECK((lines[2] == std::vector<std::string>{"filled_map.scale", "4"} && lines[3] == std::vector<std::string>{"filled_map.level", "2", "4"}));
    LCHECK(mapTooltip(7, &locked, true, false).size() == 1);  // (renamed: no id; not advanced: no scale)

    // Lying in a bed: a bed facing south has its head to the south, the camera looks north toward the foot.
    const auto south = bedFacing("south");
    LCHECK(south && south->cameraYaw == -180.0f && south->bodyTurn == 90.0f && south->dz == 1 && south->dx == 0);
    LCHECK(bedFacing("east")->cameraYaw == 90.0f && bedFacing("west")->bodyTurn == 0.0f && !bedFacing("up"));
    LCHECK(kSleepFeet + kSleepCameraUp == 1.1875);
}
