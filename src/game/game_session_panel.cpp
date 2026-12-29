#include "falcon/game/game_session.hpp"

#include "falcon/game/item_render.hpp"
#include "falcon/ui/menu_colors.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/ui/touch_panel.hpp"

#include <algorithm>
#include <cmath>

// GameSession: what the second screen shows while playing (the 3DS's, ui/touch_panel.hpp), and the map on it.

namespace falcon {

namespace {
constexpr std::uint32_t kDark = 0xFF2B2B2Bu;

void bevel(GuiGraphics& g, const Rect& r) {
    const int x1 = r.x + r.width, y1 = r.y + r.height;
    g.fill(r.x, r.y, x1, y1, 0xFF000000u);
    g.fill(r.x + 1, r.y + 1, x1 - 1, y1 - 1, menuColors.dark);
    g.fill(r.x + 1, r.y + 1, x1 - 3, y1 - 3, menuColors.light);
    g.fill(r.x + 3, r.y + 3, x1 - 3, y1 - 3, menuColors.panel);
}
}  // namespace

// The land round the player, a block a pixel, painted as a filled map is (updateMap), the player within 8 pixels of its middle: a step of 16 blocks
// moves what is painted along. ponytail: what goes off its edge is forgotten; all that is loaded at the console's render distances fits on it.
void GameSession::tickPanelMap() {
    if (!secondScreen.there() || (static_cast<long long>(playerAgeTicks_) & 3) != 0) return;
    ensureMapColors();
    const int cx = static_cast<int>(std::floor(player_.x / 16.0)) * 16 + 8, cz = static_cast<int>(std::floor(player_.z / 16.0)) * 16 + 8;
    MapData& map = panelMap_;
    if (!panelMapMade_ || map.dimension != dimension_) {
        panelMapMade_ = true;
        map.colors.fill(0);
        map.dimension = dimension_, map.centerX = cx, map.centerZ = cz;
    } else if (const int dx = cx - map.centerX, dz = cz - map.centerZ; dx != 0 || dz != 0) {
        const auto old = map.colors;
        map.colors.fill(0);
        for (int y = std::max(0, -dz); y < std::min(128, 128 - dz); ++y)
            for (int x = std::max(0, -dx); x < std::min(128, 128 - dx); ++x) map.colors[static_cast<std::size_t>(y * 128 + x)] = old[static_cast<std::size_t>((y + dz) * 128 + x + dx)];
        map.centerX = cx, map.centerZ = cz, map.changed = true;
    }
    updateMap(map, renderer_.level(), *registry_, mapColors_, player_.x, player_.z, rules().ceiling);
}

bool GameSession::renderTouchPanel(GuiGraphics& g, double millis, bool fresh) {
    using namespace touch_panel;
    // Drawn again only when something on it is not as it was: at once for the hotbar, ten times a second for the rest, and twice a second whatever
    // happens (an item's picture that has come, the glint).
    std::uint64_t hotbar = 1469598103934665603ull;
    const auto mix = [](std::uint64_t& h, std::uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    const auto mixStack = [&](const ItemStack& s) {
        mix(hotbar, s.isEmpty() ? 0 : static_cast<std::uint64_t>(s.item) + 1);
        mix(hotbar, static_cast<std::uint64_t>(s.count)), mix(hotbar, static_cast<std::uint64_t>(s.damage)), mix(hotbar, s.components.size());
    };
    for (int i = 0; i < 9; ++i) mixStack(inventory_.item(i));
    mixStack(inventory_.offhand());
    mix(hotbar, static_cast<std::uint64_t>(inventory_.selected)), mix(hotbar, static_cast<std::uint64_t>(info_.gameType));
    const int px = static_cast<int>(std::floor(player_.x)), py = static_cast<int>(std::floor(player_.y)), pz = static_cast<int>(std::floor(player_.z));
    std::uint64_t rest = static_cast<std::uint64_t>(std::lround(player_.yaw / 6.0f));
    for (const int v : {px, py, pz}) mix(rest, static_cast<std::uint64_t>(v));
    const double since = millis - panelDrawnAt_;
    if (!fresh && hotbar == panelHotbar_ && since < 500.0 && (rest == panelRest_ || since < 100.0)) return false;
    panelHotbar_ = hotbar, panelRest_ = rest, panelDrawnAt_ = millis;

    secondScreen.drawOn(true);
    g.renderer().begin(secondScreen.width, secondScreen.height, 1);
    g.beginFrame(secondScreen.width, secondScreen.height, secondScreen.width, secondScreen.height);
    g.setTimeMillis(millis);
    g.fill(0, 0, 320, 240, menuColors.pack ? menuColors.shut : 0xFF6F6F6Fu);

    // The hotbar, its items at twice their size.
    const bool items = info_.gameType != 3;  // (a spectator has none)
    g.fill(0, 0, 320, 37, 0xFF000000u);
    for (int i = 0; i < 9; ++i) {
        const Rect r = slot(i);
        g.fill(r.x, r.y, r.x + r.width, r.y + r.height, menuColors.dark);
        g.fill(r.x + 1, r.y + 1, r.x + r.width, r.y + r.height, menuColors.pack ? menuColors.slotLight : 0xFFA0A0A0u);
        g.fill(r.x + 1, r.y + 1, r.x + r.width - 1, r.y + r.height - 1, menuColors.slot);
        if (!items) continue;
        g.pushPose();
        g.pose().translate(static_cast<float>(r.x + 1), static_cast<float>(r.y + 1)).scale(2.0f);
        drawItemStack(g, itemIcons_, inventory_.item(i), 0, 0);
        g.popPose();
    }
    if (items) {
        const Rect r = slot(inventory_.selected);
        // LCE's selector: a pale raised frame with a black edge, a pixel a ring from the outside in (the left and the top, the right and the foot).
        static constexpr std::uint32_t kRings[4][2] = {{0xFF000000u, 0xFF000000u}, {0xFFE4F0E1u, 0xFF5F6D5Cu}, {0xFFA1B29Du, 0xFFA1B29Du}, {0xFF5F6D5Cu, 0xFFD5E8D0u}};
        int x0 = r.x - 2, y0 = r.y - 2, x1 = r.x + r.width + 2, y1 = r.y + r.height + 2;
        for (const auto& [light, dark] : kRings) {
            g.fill(x0, y0, x1, y0 + 1, light), g.fill(x0, y0, x0 + 1, y1, light);
            g.fill(x0, y1 - 1, x1, y1, dark), g.fill(x1 - 1, y0, x1, y1, dark);
            ++x0, ++y0, --x1, --y1;
        }
    }
    g.fill(0, 37, 320, 43, menuColors.panel);
    g.fill(0, 43, 320, 44, 0xFF000000u);

    g.fill(kCoordinates.x, kCoordinates.y, kCoordinates.x + kCoordinates.width, kCoordinates.y + kCoordinates.height, kDark);
    const std::string where = "X: " + std::to_string(px) + ", Y: " + std::to_string(py) + ", Z: " + std::to_string(pz);
    g.text(where, static_cast<float>((320 - g.textWidth(where)) / 2), static_cast<float>(kCoordinates.y + 6), 0xFFFFFFFFu);

    if (const ItemStack& off = inventory_.offhand(); items && !off.isEmpty()) {
        g.fill(kOffhand.x, kOffhand.y, kOffhand.x + 20, kOffhand.y + 20, menuColors.dark);
        g.fill(kOffhand.x + 1, kOffhand.y + 1, kOffhand.x + 19, kOffhand.y + 19, menuColors.slot);
        drawItemStack(g, itemIcons_, off, kOffhand.x + 2, kOffhand.y + 2);
    }

    // The map: the game's own parchment, the land, the player.
    const Texture2D& paper = g.textures().get("map/map_background.png");
    g.blit(paper, kMap.x, kMap.y, 0.0f, 0.0f, kMap.width, kMap.height, paper.width(), paper.height(), paper.width(), paper.height());
    if (panelMapMade_ && panelMap_.dimension == dimension_) {
        if (panelMap_.changed && (panelTexture_.id() == 0 || millis - panelMapAt_ > 700.0)) {
            panelMap_.changed = false, panelMapAt_ = millis;
            Image image;
            image.width = image.height = 128;
            image.rgba.resize(128 * 128 * 4);
            for (std::size_t i = 0; i < panelMap_.colors.size(); ++i) {
                const std::uint32_t c = mapColors_.rgb(panelMap_.colors[i]);
                image.rgba[i * 4] = static_cast<std::uint8_t>(c >> 16), image.rgba[i * 4 + 1] = static_cast<std::uint8_t>(c >> 8), image.rgba[i * 4 + 2] = static_cast<std::uint8_t>(c);
                image.rgba[i * 4 + 3] = panelMap_.colors[i] / 4 == 0 ? 0 : 255;
            }
            if (panelTexture_.id() == 0) panelTexture_ = Texture2D(image, FilterMode::Nearest);
            else panelTexture_.upload(0, 0, image);
            panelTextureX_ = panelMap_.centerX, panelTextureZ_ = panelMap_.centerZ;
        }
        const int x = kMap.x + 7, y = kMap.y + 7;
        if (panelTexture_.id() != 0) {
            g.blit(panelTexture_, x, y, 0.0f, 0.0f, 128, 128, 128, 128, 128, 128);
            // (its picture points up: north, a yaw of 180)
            const Texture2D& arrow = g.textures().get("map/decorations/player.png");
            g.pushPose();
            g.pose().translate(static_cast<float>(x + 64 + std::clamp(player_.x - panelTextureX_, -60.0, 60.0)), static_cast<float>(y + 64 + std::clamp(player_.z - panelTextureZ_, -60.0, 60.0)))
                .rotate((player_.yaw + 180.0f) * 0.017453293f);
            g.blit(arrow, -4, -4, 0.0f, 0.0f, 8, 8, arrow.width(), arrow.height(), arrow.width(), arrow.height());
            g.popPose();
        }
    }

    static const auto chest = itemRegistry().find("chest"), table = itemRegistry().find("crafting_table");
    for (int i = 0; i < 3; ++i) {
        const Rect r = button(i);
        bevel(g, r);
        const int cx = r.x + r.width / 2, cy = r.y + r.height / 2;
        if (i == 2) {
            for (const int x : {cx - 9, cx + 3}) g.fill(x, cy - 10, x + 7, cy + 10, menuColors.ink);
        } else if (const auto& item = i == 0 ? chest : table) {
            g.pushPose();
            g.pose().translate(static_cast<float>(cx - 16), static_cast<float>(cy - 16)).scale(2.0f);
            drawItem(g, itemIcons_, ItemStack(*item, 1), 0, 0);
            g.popPose();
        }
    }
    g.renderer().end();
    secondScreen.drawOn(false);
    return true;
}

}  // namespace falcon
