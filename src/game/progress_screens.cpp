#include "falcon/game/progress_screens.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/item_registry.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

namespace falcon {
namespace {

// A name from the language, or `fallback` when the key has no entry (the lookup answers with the key itself then).
std::string translated(const Screen* /*unused*/, const std::string& value, const std::string& key, const std::string& fallback) {
    return value.empty() || value == key ? fallback : value;
}

std::string prettyName(std::string id) {
    for (char& c : id) {
        if (c == '_') c = ' ';
    }
    if (!id.empty()) id[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(id[0])));
    return id;
}

std::string withCommas(std::int64_t n) {
    std::string digits = std::to_string(n < 0 ? -n : n);
    for (int i = static_cast<int>(digits.size()) - 3; i > 0; i -= 3) digits.insert(static_cast<std::size_t>(i), ",");
    return (n < 0 ? "-" : "") + digits;
}

std::string fixed(double v, int decimals) {
    char buffer[48];
    std::snprintf(buffer, sizeof(buffer), "%.*f", decimals, v);
    return buffer;
}

// The game's StatFormatters: a time in ticks as days, hours, minutes or seconds, a distance in centimetres as km, m or cm, damage in tenths of a heart.
std::string formatTime(std::int64_t ticks) {
    const double seconds = static_cast<double>(ticks) / 20.0, minutes = seconds / 60.0, hours = minutes / 60.0, days = hours / 24.0;
    if (days > 0.5) return fixed(days, 2) + " d";
    if (hours > 0.5) return fixed(hours, 2) + " h";
    if (minutes > 0.5) return fixed(minutes, 2) + " m";
    return fixed(seconds, 2) + " s";
}
std::string formatDistance(std::int64_t centimetres) {
    const double metres = static_cast<double>(centimetres) / 100.0, km = metres / 1000.0;
    if (km > 0.5) return fixed(km, 2) + " km";
    if (metres > 0.5) return fixed(metres, 2) + " m";
    return std::to_string(centimetres) + " cm";
}

// The `index`-th category's tab over the window: the console look's are a seventh of it wide, as the crafting screen's.
Rect advancementTab(const Rect& window, int index) {
    if (consoleStyle) return consoleTabRect(window, 7, index, 26);
    return {window.x + 4 + index * 32, window.y - 28, 28, 32};
}

}  // namespace

// ---- Advancements ---------------------------------------------------------------------------------------------------

void AdvancementsScreen::init() { selectTab(tab_); }

void AdvancementsScreen::onClose() {
    if (services_.session != nullptr) services_.session->tellAdvancementTab({});
    Screen::onClose();
}

void AdvancementsScreen::selectTab(int tab) {
    tab_ = tab;
    centred_ = false;
    const AdvancementTree* tree = services_.session != nullptr ? services_.session->advancementTree() : nullptr;
    if (tree != nullptr && tab >= 0 && tab < static_cast<int>(tree->roots().size())) services_.session->tellAdvancementTab(tree->all()[static_cast<std::size_t>(tree->roots()[static_cast<std::size_t>(tab)])].id);
}

void AdvancementsScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    g.setTimeMillis(time.millis);
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    GameSession* session = services_.session;
    const AdvancementTree* tree = session != nullptr ? session->advancementTree() : nullptr;
    const int winX = (width_ - kWindowWidth) / 2, winY = (height_ - kWindowHeight) / 2;
    const int insideX = winX + kInsideX, insideY = winY + kInsideY;
    const std::set<std::string> none;
    const std::set<std::string>& progress = session != nullptr ? session->advancements() : none;
    const int tabs = tree != nullptr ? static_cast<int>(tree->roots().size()) : 0;
    if (const auto picked = session != nullptr ? session->consumeAdvancementTab() : std::nullopt) {
        for (int i = 0; i < tabs; ++i) {
            if (tree->all()[static_cast<std::size_t>(tree->roots()[static_cast<std::size_t>(i)])].id == *picked && i != tab_) tab_ = i, centred_ = false;
        }
    }
    tab_ = std::clamp(tab_, 0, std::max(0, tabs - 1));

    // The tabs (behind the window), the tree inside it, then the window's frame over both.
    const Rect window{winX, winY, kWindowWidth, kWindowHeight};
    if (consoleStyle) {
        consolePanel(g, winX, winY, kWindowWidth, kWindowHeight);
        for (int i = 0; i < tabs; ++i) consoleTab(g, advancementTab(window, i), window, i == tab_);
        consoleWell(g, insideX - 1, insideY - 1, kInsideWidth + 2, kInsideHeight + 2);
    }
    for (int i = 0; i < tabs && !consoleStyle; ++i) {
        const std::string place = i == 0 ? "left" : "middle";
        g.blitSprite(std::string("advancements/tab_above_") + place + (i == tab_ ? "_selected" : ""), winX + 4 + i * 32, winY - 28, 28, 32);
    }
    std::vector<int> nodes;
    int hovered = -1;
    if (tree != nullptr && tabs > 0) {
        const int root = tree->roots()[static_cast<std::size_t>(tab_)];
        nodes = tree->tabOf(root);
        const AdvancementDef& rootDef = tree->all()[static_cast<std::size_t>(root)];
        if (!centred_) {  // the tree starts in the middle of the window
            float minX = 1.0e9f, maxX = -1.0e9f, minY = 1.0e9f, maxY = -1.0e9f;
            for (const int n : nodes) {
                if (!tree->visible(n, progress)) continue;  // (what shows is put in the middle, not the whole tree)
                const AdvancementDef& d = tree->all()[static_cast<std::size_t>(n)];
                minX = std::min(minX, d.x * 28.0f), maxX = std::max(maxX, d.x * 28.0f + 26.0f);
                minY = std::min(minY, d.y * 27.0f), maxY = std::max(maxY, d.y * 27.0f + 26.0f);
            }
            scrollX_ = std::floor(kInsideWidth / 2.0 - (maxX + minX) / 2.0);
            scrollY_ = std::floor(kInsideHeight / 2.0 - (maxY + minY) / 2.0);
            centred_ = true;
        }
        g.enableScissor(insideX, insideY, insideX + kInsideWidth, insideY + kInsideHeight);
        g.fill(insideX, insideY, insideX + kInsideWidth, insideY + kInsideHeight, 0xFF000000u);
        const std::string background = rootDef.background.empty() ? "gui/advancements/backgrounds/stone" : rootDef.background;
        const Texture2D& tile = g.textures().get(background + ".png");
        const int offX = static_cast<int>(std::floor(std::fmod(scrollX_, 16.0) + 16.0)) % 16, offY = static_cast<int>(std::floor(std::fmod(scrollY_, 16.0) + 16.0)) % 16;
        for (int ty = -1; ty * 16 < kInsideHeight; ++ty) {
            for (int tx = -1; tx * 16 < kInsideWidth; ++tx) g.blit(tile, insideX + tx * 16 + offX, insideY + ty * 16 + offY, 0.0f, 0.0f, 16, 16, 16, 16);
        }
        const auto nodeX = [&](const AdvancementDef& d) { return insideX + static_cast<int>(std::floor(scrollX_ + d.x * 28.0f)); };
        const auto nodeY = [&](const AdvancementDef& d) { return insideY + static_cast<int>(std::floor(scrollY_ + d.y * 27.0f)); };
        // The lines from a parent to its children: black under white while it is not done, white when it is.
        for (const int n : nodes) {
            const AdvancementDef& d = tree->all()[static_cast<std::size_t>(n)];
            if (!tree->visible(n, progress)) continue;
            for (const int c : d.children) {
                if (!tree->visible(c, progress)) continue;
                const AdvancementDef& child = tree->all()[static_cast<std::size_t>(c)];
                const bool lit = progress.count(child.id) != 0;
                const int x0 = nodeX(d) + 13, y0 = nodeY(d) + 13, x1 = nodeX(child) + 13, y1 = nodeY(child) + 13, mid = x0 + (x1 - x0) / 2;
                const std::uint32_t outline = 0xFF000000u, colour = lit ? 0xFFFFFFFFu : 0xFF808080u;
                const auto hline = [&](int xa, int xb, int y, std::uint32_t colour2, int half) { g.fill(std::min(xa, xb) - half, y - half, std::max(xa, xb) + 1 + half, y + 1 + half, colour2); };
                const auto vline = [&](int x, int ya, int yb, std::uint32_t colour2, int half) { g.fill(x - half, std::min(ya, yb) - half, x + 1 + half, std::max(ya, yb) + 1 + half, colour2); };
                hline(x0, mid, y0, outline, 1), vline(mid, y0, y1, outline, 1), hline(mid, x1, y1, outline, 1);
                hline(x0, mid, y0, colour, 0), vline(mid, y0, y1, colour, 0), hline(mid, x1, y1, colour, 0);
            }
        }
        for (const int n : nodes) {
            const AdvancementDef& d = tree->all()[static_cast<std::size_t>(n)];
            if (!tree->visible(n, progress)) continue;
            const int nx = nodeX(d), ny = nodeY(d);
            const bool done = progress.count(d.id) != 0;
            g.blitSprite(std::string("advancements/") + d.frame + "_frame_" + (done ? "obtained" : "unobtained"), nx, ny, 26, 26);
            if (session != nullptr) {
                if (const auto item = itemRegistry().find(d.icon)) drawItem(g, session->itemIcons(), ItemStack(*item), nx + 5, ny + 5);
            }
            if (mouseX >= nx && mouseX < nx + 26 && mouseY >= ny && mouseY < ny + 26 && mouseX >= insideX && mouseX < insideX + kInsideWidth && mouseY >= insideY && mouseY < insideY + kInsideHeight) {
                hovered = n;
            }
        }
        g.disableScissor();
    }
    if (!consoleStyle) g.blit(g.textures().get("gui/advancements/window.png"), winX, winY, 0.0f, 0.0f, kWindowWidth, kWindowHeight, 256, 256);
    // The icons of the tabs, the title and how much is done.
    for (int i = 0; i < tabs && session != nullptr; ++i) {
        const AdvancementDef& root = tree->all()[static_cast<std::size_t>(tree->roots()[static_cast<std::size_t>(i)])];
        if (const auto item = itemRegistry().find(root.icon)) drawItem(g, session->itemIcons(), ItemStack(*item), advancementTab(window, i).x + advancementTab(window, i).width / 2 - 8, winY - 28 + (consoleStyle ? (i == tab_ ? 7 : 9) : 9));
    }
    g.text(text("gui.advancements"), static_cast<float>(winX + 8), static_cast<float>(winY + 6), 0xFF404040u, false);
    if (tree != nullptr && tabs > 0) {
        const auto [done, total] = tree->count(tree->roots()[static_cast<std::size_t>(tab_)], progress);
        const std::string count = std::to_string(done) + "/" + std::to_string(total);
        g.text(count, static_cast<float>(winX + kWindowWidth - 8 - g.textWidth(count)), static_cast<float>(winY + 6), 0xFF404040u, false);
    } else {
        const std::string empty = text("advancements.empty");
        g.text(empty, static_cast<float>(winX + kWindowWidth / 2 - g.textWidth(empty) / 2), static_cast<float>(winY + 70), 0xFFFFFFFFu);
        g.text(text("advancements.sad_label"), static_cast<float>(winX + kWindowWidth / 2 - 4), static_cast<float>(winY + 90), 0xFFFFFFFFu);
    }
    if (hovered >= 0) {  // what it is called and what it asks for
        const AdvancementDef& d = tree->all()[static_cast<std::size_t>(hovered)];
        const std::string title = !d.title.empty() ? d.title : translated(this, text(d.titleKey()), d.titleKey(), d.id), description = !d.title.empty() ? d.description : translated(this, text(d.descriptionKey()), d.descriptionKey(), "");
        const int nx = insideX + static_cast<int>(std::floor(scrollX_ + d.x * 28.0f)), ny = insideY + static_cast<int>(std::floor(scrollY_ + d.y * 27.0f));
        g.setTooltip(description.empty() ? title : title + "\n" + description, mouseX, mouseY, nx, ny, 26, 26);
    }
    Screen::render(g, mouseX, mouseY, time);
}

bool AdvancementsScreen::mouseClicked(double x, double y, int button) {
    if (button != 0) return false;
    GameSession* session = services_.session;
    const AdvancementTree* tree = session != nullptr ? session->advancementTree() : nullptr;
    const int winX = (width_ - kWindowWidth) / 2, winY = (height_ - kWindowHeight) / 2;
    const int tabs = tree != nullptr ? static_cast<int>(tree->roots().size()) : 0;
    for (int i = 0; i < tabs; ++i) {
        const Rect tab = advancementTab({winX, winY, kWindowWidth, kWindowHeight}, i);
        if (x >= tab.x && x < tab.x + tab.width && y >= tab.y && y < tab.y + tab.height) {
            navigator_.playButtonClick();
            selectTab(i);
            return true;
        }
    }
    if (x >= winX + kInsideX && x < winX + kInsideX + kInsideWidth && y >= winY + kInsideY && y < winY + kInsideY + kInsideHeight) {
        dragging_ = true;
        lastX_ = x;
        lastY_ = y;
        return true;
    }
    return false;
}

void AdvancementsScreen::mouseDragged(double x, double y) {
    if (!dragging_) return;
    scrollX_ += x - lastX_;
    scrollY_ += y - lastY_;
    lastX_ = x;
    lastY_ = y;
}

void AdvancementsScreen::mouseReleased(double, double, int) { dragging_ = false; }

// ---- Statistics -----------------------------------------------------------------------------------------------------

void StatisticsScreen::init() {
    constexpr int kGap = 4;
    const int kButtonWidth = secondScreen.roomy() ? 96 : 100;
    const bool roomy = secondScreen.roomy();  // (tall buttons at the foot, and B is Done)
    const int startX = (width_ - (3 * kButtonWidth + 2 * kGap)) / 2, y = height_ - (roomy ? 41 : 52);
    static constexpr const char* kTabs[3] = {"stat.generalButton", "stat.itemsButton", "stat.mobsButton"};
    for (int i = 0; i < 3; ++i) {
        addButton(text(kTabs[i]), {startX + i * (kButtonWidth + kGap), y, kButtonWidth, roomy ? 28 : 20}, [this, i] {
            tab_ = i;
            scroll_ = 0.0;
            list_ = rows();
        });
    }
    if (!roomy) addButton(text("gui.done"), {width_ / 2 - 100, height_ - 28, 200, 20}, [this] { onClose(); });
    if (services_.session != nullptr) services_.session->askStats();
    list_ = rows();  // (built as the screen opens, as a tab is picked and as a server answers, not every frame)
}

std::vector<StatisticsScreen::Row> StatisticsScreen::rows() const {
    std::vector<Row> out;
    const GameSession* session = services_.session;
    if (session == nullptr) return out;
    const auto nameOf = [this](const std::string& id) {
        for (const char* kind : {"block.minecraft.", "item.minecraft."}) {
            const std::string key = std::string(kind) + id;
            const std::string value = text(key);
            if (!value.empty() && value != key) return value;
        }
        return prettyName(id);
    };
    if (tab_ == 0) {
        // The game's custom statistics (the custom_stat registry), shown by name; how each is written goes by its ending or start.
        static constexpr const char* kGeneral[] = {
            "animals_bred", "aviate_one_cm", "bell_ring", "boat_one_cm", "clean_armor", "clean_banner", "clean_shulker_box", "climb_one_cm", "crouch_one_cm",
            "damage_absorbed", "damage_blocked_by_shield", "damage_dealt", "damage_dealt_absorbed", "damage_dealt_resisted", "damage_resisted", "damage_taken",
            "deaths", "drop", "eat_cake_slice", "enchant_item", "fall_one_cm", "fill_cauldron", "fish_caught", "fly_one_cm", "happy_ghast_one_cm", "horse_one_cm",
            "inspect_dispenser", "inspect_dropper", "inspect_hopper", "interact_with_anvil", "interact_with_beacon", "interact_with_blast_furnace",
            "interact_with_brewingstand", "interact_with_campfire", "interact_with_cartography_table", "interact_with_crafting_table", "interact_with_furnace",
            "interact_with_grindstone", "interact_with_lectern", "interact_with_loom", "interact_with_smithing_table", "interact_with_smoker",
            "interact_with_stonecutter", "jump", "leave_game", "minecart_one_cm", "mob_kills", "nautilus_one_cm", "open_barrel", "open_chest", "open_enderchest",
            "open_shulker_box", "pig_one_cm", "play_noteblock", "play_record", "play_time", "player_kills", "pot_flower", "raid_trigger", "raid_win",
            "sleep_in_bed", "sleep_in_straw_bed", "sneak_time", "sprint_one_cm", "strider_one_cm", "swim_one_cm", "talked_to_villager", "target_hit",
            "time_since_death", "time_since_rest", "total_world_time", "traded_with_villager", "trigger_trapped_chest", "tune_noteblock", "use_cauldron",
            "walk_on_water_one_cm", "walk_one_cm", "walk_under_water_one_cm"};
        for (const std::string id : kGeneral) {
            const std::int64_t v = session->stat("custom/" + id);
            const std::string key = "stat.minecraft." + id;
            Row row;
            row.name = translated(this, text(key), key, prettyName(id));
            row.values = {id.ends_with("_time") || id.starts_with("time_") ? formatTime(v) : id.ends_with("_one_cm") ? formatDistance(v)
                          : id.starts_with("damage_") ? fixed(static_cast<double>(v) / 10.0, 1) : withCommas(v)};
            out.push_back(std::move(row));
        }
        std::sort(out.begin(), out.end(), [](const Row& a, const Row& c) { return a.name < c.name; });
    } else if (tab_ == 1) {
        static constexpr const char* kKinds[] = {"mined/", "crafted/", "dropped/", "picked_up/"};
        std::set<std::string> names;
        for (const auto& [key, value] : session->stats()) {
            for (const std::string_view kind : kKinds) {
                if (key.starts_with(kind)) names.insert(key.substr(kind.size()));
            }
        }
        out.push_back({"", {"Mined", "Crafted", "Dropped", "Got"}});
        for (const std::string& n : names) {
            Row row{nameOf(n), {}};
            for (const char* kind : kKinds) row.values.push_back(withCommas(session->stat(kind + n)));
            out.push_back(std::move(row));
        }
        if (names.empty()) out.push_back({"Nothing mined, made or picked up yet.", {}});
    } else {
        std::set<std::string> names;
        for (const auto& [key, value] : session->stats()) {
            if (key.starts_with("killed/")) names.insert(key.substr(7));
            if (key.starts_with("killed_by/")) names.insert(key.substr(10));
        }
        out.push_back({"", {"Killed", "Killed you"}});
        for (const std::string& id : names) {
            const std::string k = "entity.minecraft." + id;
            out.push_back({translated(this, text(k), k, prettyName(id)), {withCommas(session->stat("killed/" + id)), withCommas(session->stat("killed_by/" + id))}});
        }
        if (names.empty()) out.push_back({"No mob has been killed yet.", {}});
    }
    return out;
}

void StatisticsScreen::render(GuiGraphics& g, int mouseX, int mouseY, const FrameTime& time) {
    if (services_.session != nullptr && services_.session->statsRevision() != revision_) revision_ = services_.session->statsRevision(), list_ = rows();
    ui().drawBackdrop(g, width_, height_, time.deltaTicks);
    const std::string title = text("gui.stats");
    if (secondScreen.roomy()) consolePanel(g, 6, 30, width_ - 12, height_ - 36), consoleTitle(g, title, width_);
    else g.text(title, static_cast<float>(width_ / 2 - g.textWidth(title) / 2), 14.0f, kWhite);
    const int listW = std::min(width_ - (secondScreen.roomy() ? 24 : 40), 360), listX = (width_ - listW) / 2, top = secondScreen.roomy() ? 36 : 32, bottom = height_ - (secondScreen.roomy() ? 45 : 60), rowH = 14;
    g.fill(listX, top, listX + listW, bottom, secondScreen.roomy() ? 0xFF3C3C3Cu : 0x90000000u);
    const std::vector<Row>& list = list_;
    // Columns stand 90 apart, closer where four of them and a name would not fit.
    const std::size_t columns = tab_ == 1 ? 4 : tab_ == 2 ? 2 : 1;
    const int column = std::min(90, (listW - 88) / static_cast<int>(columns));
    const double maxScroll = std::max(0.0, static_cast<double>(list.size()) * rowH - (bottom - top));
    scroll_ = std::clamp(scroll_, 0.0, maxScroll);
    g.enableScissor(listX, top, listX + listW, bottom);
    int y = top - static_cast<int>(scroll_);
    for (std::size_t i = 0; i < list.size(); ++i, y += rowH) {
        if (y + rowH < top || y > bottom) continue;
        if (i % 2 == 0) g.fill(listX, y, listX + listW, y + rowH, 0x30FFFFFFu);
        const int room = listW - 12 - static_cast<int>(list[i].values.size()) * column;
        const bool pointed = mouseX >= listX && mouseX < listX + listW && mouseY >= std::max(y, top) && mouseY < std::min(y + rowH, bottom);
        g.textIn(list[i].name, static_cast<float>(listX + 6), static_cast<float>(y + 3), room, kWhite, pointed);
        // The values stand from the right edge: the last one flush right, the one before it a column to the left.
        int x = listX + listW - 6;
        for (auto it = list[i].values.rbegin(); it != list[i].values.rend(); ++it) {
            g.text(*it, static_cast<float>(x - g.textWidth(*it)), static_cast<float>(y + 3), 0xFFE0E0E0u);
            x -= column;
        }
    }
    g.disableScissor();
    Screen::render(g, mouseX, mouseY, time);
}

// A finger moves the list with it (there is no wheel to do it).
bool StatisticsScreen::mouseClicked(double x, double y, int button) {
    if (Screen::mouseClicked(x, y, button)) return true;
    dragged_ = secondScreen.roomy() && button == 0, lastY_ = y;
    return dragged_;
}

void StatisticsScreen::mouseDragged(double x, double y) {
    if (!dragged_) return Screen::mouseDragged(x, y);
    scroll_ += lastY_ - y, lastY_ = y;
}

void StatisticsScreen::mouseReleased(double x, double y, int button) {
    dragged_ = false;
    Screen::mouseReleased(x, y, button);
}

bool StatisticsScreen::mouseScrolled(double, double, double dy) {
    scroll_ -= dy * 14.0;
    return true;
}

// ---- World Options and Game Rules -----------------------------------------------------------------------------------

// LCE's Host Options: the rules a host changes most as ticks, the time, the difficulty and the mode in one list; the rest behind the last button.
void WorldOptionsScreen::addHostOptions(GameSession& session) {
    const bool host = session.allowCommands() && !session.isRemote();
    const auto add = [this, host](std::unique_ptr<Widget> widget) {
        widget->active = widget->active && host;
        addBig(std::move(widget));
    };
    // (first: the rest can be changed only with it)
    if (!session.isRemote()) addBig(makeToggle("Host Privileges", session.allowCommands(), kBigWidth, [this, &session](bool on) {
        session.setAllowCommands(on);
        relayout();
    }));
    static constexpr const char* kFire = "fire_spread_radius_around_player";  // (0 is off)
    add(makeToggle("Fire Spreads", session.gameRuleValue(kFire) != "0", kBigWidth, [&session](bool on) { session.setGameRule(kFire, on ? GameSession::knownGameRules().at(kFire) : "0"); }));
    static constexpr std::array<std::pair<const char*, const char*>, 6> kRules = {{{"tnt_explodes", "TNT Explodes"}, {"advance_time", "Daylight Cycle"}, {"advance_weather", "Weather Cycle"},
                                                                                {"keep_inventory", "Keep Inventory"}, {"spawn_mobs", "Mob Spawning"}, {"mob_griefing", "Mob Griefing"}}};
    for (const auto& [rule, label] : kRules)
        add(makeToggle(label, session.gameRuleValue(rule) == "true", kBigWidth, [&session, rule = rule](bool on) { session.setGameRule(rule, on ? "true" : "false"); }));
    const auto button = [&](const char* label, std::function<void()> press) {
        auto b = std::make_unique<Button>(label, 0, 0, kBigWidth, 18);
        b->onPress = std::move(press);
        add(std::move(b));
    };
    button("Set Day", [&session] { session.setDayTime(1000); });
    button("Set Night", [&session] { session.setDayTime(13000); });
    addBig(makeChoice("options.difficulty", {"options.difficulty.peaceful", "options.difficulty.easy", "options.difficulty.normal", "options.difficulty.hard"}, session.difficulty(), kBigWidth,
                      [&session](int i) { session.setDifficulty(i); }));
    add(makeChoice("selectWorld.gameMode", {"gameMode.survival", "gameMode.creative", "gameMode.adventure", "gameMode.spectator"}, session.gameType(), kBigWidth,
                   [&session](int i) { session.requestGameType(i); }));
    add(makeLink("editGamerule.inGame.button", kBigWidth, [this] { return std::make_unique<GameRulesScreen>(navigator_, services_); }));
}

void WorldOptionsScreen::addOptions() {
    GameSession* session = services_.session;
    if (session == nullptr) return;
    if (consoleStyle) return addHostOptions(*session);
    addHeader(text("options.worldOptions.general.title"));

    static const std::array<const char*, 4> kDifficulty = {"options.difficulty.peaceful", "options.difficulty.easy", "options.difficulty.normal", "options.difficulty.hard"};
    auto difficulty = makeChoice("options.difficulty", {kDifficulty[0], kDifficulty[1], kDifficulty[2], kDifficulty[3]}, session->difficulty(), kBigWidth, nullptr);
    CycleButton* difficultyRaw = difficulty.get();
    const auto tip = [this](int i) { return text(std::string(kDifficulty[static_cast<std::size_t>(i)]) + ".info"); };
    difficultyRaw->tooltip = tip(session->difficulty());
    difficulty->onChange = [this, difficultyRaw, tip](int i) {
        if (services_.session != nullptr) services_.session->setDifficulty(i);
        difficultyRaw->tooltip = tip(i);
    };
    addBig(std::move(difficulty));

    auto mode = makeChoice("Game Mode", {"gameMode.survival", "gameMode.creative", "gameMode.adventure", "gameMode.spectator"}, session->gameType(), kSmallWidth,
                           [this](int i) {
                               if (services_.session != nullptr) services_.session->requestGameType(i);
                           });
    auto rules = makeLink("editGamerule.inGame.button", kSmallWidth, [this] { return std::make_unique<GameRulesScreen>(navigator_, services_); });
    mode->active = session->allowCommands();
    rules->active = session->allowCommands();
    if (!session->allowCommands()) {
        mode->tooltip = text("options.worldOptions.game_mode.disabled.operator.tooltip");
        rules->tooltip = text("editGamerule.inGame.disabled.tooltip");
    }
    Widget* modeRaw = mode.get();
    Widget* rulesRaw = rules.get();
    addPair(std::move(mode), std::move(rules));

    auto cheats = makeToggle("selectWorld.allowCommands", session->allowCommands(), kBigWidth, [this, modeRaw, rulesRaw](bool on) {
        if (services_.session == nullptr) return;
        services_.session->setAllowCommands(on);
        modeRaw->active = on;
        rulesRaw->active = on;
        modeRaw->tooltip = on ? std::string() : text("options.worldOptions.game_mode.disabled.operator.tooltip");
        rulesRaw->tooltip = on ? std::string() : text("editGamerule.inGame.disabled.tooltip");
    });
    cheats->tooltip = text("options.worldOptions.allow_commands.tooltip");
    addBig(std::move(cheats));
}

void GameRulesScreen::addOptions() {
    // (a world's rules, or those of one about to be made)
    if (fresh_ == nullptr && services_.session == nullptr) return;
    const auto valueOf = [this](const std::string& rule, const std::string& fallback) {
        if (fresh_ == nullptr) return services_.session->gameRuleValue(rule);
        const auto it = fresh_->find(rule);
        return it != fresh_->end() ? it->second : fallback;
    };
    const auto set = [this](const std::string& rule, const std::string& value) {
        if (fresh_ == nullptr) {
            if (services_.session != nullptr) services_.session->setGameRule(rule, value);
        } else if (value == GameSession::knownGameRules().at(rule)) {
            fresh_->erase(rule);
        } else {
            (*fresh_)[rule] = value;
        }
    };
    std::vector<std::unique_ptr<Widget>> widgets;
    for (const auto& [rule, fallback] : GameSession::knownGameRules()) {
        const std::string label = prettyName(rule);
        const std::string defaults = formatLanguageString(text("editGamerule.default"), {fallback});
        if (fallback == "true" || fallback == "false") {
            auto toggle = makeToggle(label, valueOf(rule, fallback) == "true", kSmallWidth, [set, rule](bool on) { set(rule, on ? "true" : "false"); });
            toggle->tooltip = defaults;
            widgets.push_back(std::move(toggle));
        } else {
            const int value = std::atoi(valueOf(rule, fallback).c_str()), base = std::atoi(fallback.c_str());
            const int min = rule == "fire_spread_radius_around_player" ? -1 : 0, max = std::max({100, base * 2, value});
            auto slider = makeIntSlider(min, max, std::clamp(value, min, max), kSmallWidth, [label](int n) { return label + ": " + std::to_string(n); }, [set, rule](int n) { set(rule, std::to_string(n)); });
            slider->tooltip = defaults;
            widgets.push_back(std::move(slider));
        }
    }
    for (std::size_t i = 0; i < widgets.size(); i += 2) {
        std::unique_ptr<Widget> second;
        if (i + 1 < widgets.size()) second = std::move(widgets[i + 1]);
        addPair(std::move(widgets[i]), std::move(second));
    }
}

}  // namespace falcon
