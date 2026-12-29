#include "falcon/game/select_world_screen.hpp"
#include "falcon/util/log.hpp"

#include "falcon/game/create_world_screen.hpp"
#include "falcon/game/edit_world_screen.hpp"
#include "falcon/game/join_multiplayer_screen.hpp"
#include "falcon/game/safety_screen.hpp"
#include "falcon/game/world_setup_screens.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/level_summary.hpp"
#include "falcon/world/level_info.hpp"
#include "falcon/world/new_world.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>

namespace falcon {
namespace {

constexpr int kRowWidth = 270;
constexpr int kRowHeight = 36;
constexpr int kConsoleFoot = 14;     // (the console look: the line about the world pointed at)
constexpr int kTextMaxWidth = 231;  // 270 - (2 + 32 + 3) - 2: fixed for every entry and window size
constexpr std::uint32_t kGrey = 0xFF808080u;
constexpr auto kDoubleClick = std::chrono::milliseconds(250);

std::string toLower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The longest start of `text` that is at most `maxWidth` wide (whole characters only).
std::string cutToWidth(const GuiGraphics& g, std::string text, int maxWidth) {
    while (!text.empty() && g.textWidth(text) > maxWidth) {
        std::size_t n = text.size();
        do {
            --n;
        } while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80);
        text.resize(n);
    }
    return text;
}

// The text, or its start followed by "..." if it is too wide (the game's CLAMPED overflow).
std::string clipText(const GuiGraphics& g, const std::string& text, int maxWidth) {
    if (g.textWidth(text) <= maxWidth) return text;
    return cutToWidth(g, text, maxWidth - g.textWidth("...")) + "...";
}

// The same for a line made of differently coloured pieces.
std::vector<InfoSegment> clipSegments(const GuiGraphics& g, const std::vector<InfoSegment>& segments, int maxWidth) {
    int total = 0;
    for (const InfoSegment& s : segments) total += g.textWidth(s.text);
    if (total <= maxWidth) return segments;

    std::vector<InfoSegment> out;
    int budget = maxWidth - g.textWidth("...");
    for (const InfoSegment& s : segments) {
        const int w = g.textWidth(s.text);
        if (w <= budget) {
            out.push_back(s);
            budget -= w;
            continue;
        }
        InfoSegment cut = s;
        cut.text = cutToWidth(g, s.text, budget);
        out.push_back(cut);
        break;
    }
    out.push_back({"...", 0, false});
    return out;
}

// One world in the list: icon, name, "folder (date)" and the info line.
class WorldEntry : public ScrollList::Entry {
public:
    WorldEntry(std::shared_ptr<const LevelSummary> summary, const Language& language,
               std::function<void(const std::string& id)> join)
        : Entry(consoleStyle ? kPlayGameRowHeight : kRowHeight),
          summary_(std::move(summary)),
          segments_(levelInfoSegments(*summary_, language)),
          idLine_(levelIdLine(*summary_)),
          join_(std::move(join)) {
        if (summary_->icon) icon_.emplace(*summary_->icon, FilterMode::Nearest);
    }

    void render(GuiGraphics& g, const Rect& r, int mouseX, int mouseY, const ScrollList::RowState& state) override {
        const int size = consoleStyle ? 20 : 32;
        const int contentX = r.x + (consoleStyle ? 5 : 2);
        const int contentY = r.y + (consoleStyle ? (r.height - size) / 2 : 2);

        if (icon_) {
            g.blit(*icon_, contentX, contentY, 0.0f, 0.0f, size, size, 64, 64, 64, 64);
        } else {
            const Texture2D& unknown = g.textures().get("misc/unknown_server.png");
            g.blit(unknown, contentX, contentY, 0.0f, 0.0f, size, size, unknown.width(), unknown.height(),
                   unknown.width(), unknown.height());
        }
        if (consoleStyle) {  // LCE: the picture and the name alone (the screen says the rest at the panel's foot)
            return labelIn(g, summary_->displayName(), r.x + 33, r.y + r.height / 2, r.width - 38, state.hovered ? 0xFFFFFF40u : kWhite, state.hovered);
        }

        const int textX = r.x + 37;
        g.textIn(summary_->displayName(), static_cast<float>(textX), static_cast<float>(r.y + 3), kTextMaxWidth, kWhite, state.hovered);
        g.textIn(idLine_, static_cast<float>(textX), static_cast<float>(r.y + 14), kTextMaxWidth, kGrey, state.hovered);
        float x = static_cast<float>(textX);
        for (const InfoSegment& s : clipSegments(g, segments_, kTextMaxWidth)) {
            g.text(s.text, x, static_cast<float>(r.y + 23), s.color != 0 ? s.color : kGrey);
            x += static_cast<float>(g.textWidth(s.text));
        }

        if (state.hovered) drawOverlay(g, contentX, contentY, mouseX, mouseY);
    }

    ScrollList::ClickOutcome mouseClicked(const Rect& r, double px, double py, int /*button*/) override {
        if (consoleStyle || !summary_->primaryActionActive()) return {};  // (the console look: the list opens the row) a disabled world can be selected, never opened
        const auto now = std::chrono::steady_clock::now();
        const bool doubleClick = lastClick_ && now - *lastClick_ < kDoubleClick;
        lastClick_ = now;
        const bool onIcon = px >= r.x + 2 && px < r.x + 34 && py >= r.y + 2 && py < r.y + 34;
        if (!doubleClick && !onIcon) return {};
        lastClick_.reset();
        join_(summary_->id);
        return {true, true};
    }

    [[nodiscard]] const LevelSummary& summary() const { return *summary_; }

private:
    // The join arrow (or a warning badge) over the icon while the row is hovered.
    void drawOverlay(GuiGraphics& g, int cx, int cy, int mouseX, int mouseY) const {
        g.fill(cx, cy, cx + 32, cy + 32, 0xA0909090u);
        const bool overIcon = mouseX >= cx && mouseX < cx + 32 && mouseY >= cy && mouseY < cy + 32;
        const auto sprite = [&](const char* name) {
            g.blitSprite(std::string("world_list/") + name + (overIcon ? "_highlighted" : ""), cx, cy, 32, 32);
        };
        const LevelSummary& s = *summary_;
        if (s.kind != WorldKind::Normal) {
            sprite("error");
            sprite("marked_join");
        } else if (s.locked || s.requiresManualConversion || !s.compatible) {
            sprite("error");
        } else if (s.shouldBackup()) {
            sprite("marked_join");
            if (s.backup == BackupStatus::Downgrade) sprite("error");
            if (overIcon) g.requestCursor(CursorType::PointingHand);
        } else {
            sprite("join");
            if (overIcon) g.requestCursor(CursorType::PointingHand);
        }
    }

    std::shared_ptr<const LevelSummary> summary_;
    std::vector<InfoSegment> segments_;
    std::string idLine_;
    std::function<void(const std::string&)> join_;
    std::optional<Texture2D> icon_;
    std::optional<std::chrono::steady_clock::time_point> lastClick_;
};

// The only row while the saves folder is being read.
class LoadingEntry : public ScrollList::Entry {
public:
    LoadingEntry(std::string label, int screenWidth) : Entry(kRowHeight), label_(std::move(label)), screenWidth_(screenWidth) {}

    void render(GuiGraphics& g, const Rect& r, int, int, const ScrollList::RowState&) override {
        static constexpr const char* kFrames[] = {"O o o", "o O o", "o o O", "o O o"};
        const int y = r.y + 13;
        g.text(label_, static_cast<float>((screenWidth_ - g.textWidth(label_)) / 2), static_cast<float>(y), kWhite);
        const std::string dots = kFrames[(static_cast<long long>(g.timeMillis()) / 300) % 4];
        g.text(dots, static_cast<float>((screenWidth_ - g.textWidth(dots)) / 2), static_cast<float>(y + 9), kGrey);
    }

private:
    std::string label_;
    int screenWidth_;
};

}  // namespace

SelectWorldLayout computeSelectWorldLayout(int width, int height, int titleWidth) {
    constexpr int kHeader = 49;
    constexpr int kFooter = 60;
    constexpr int kSearchWidth = 200;
    SelectWorldLayout l;
    const int hx = (width - kSearchWidth) / 2;
    l.title = {hx + (kSearchWidth - titleWidth) / 2, 8, titleWidth, 9};
    l.search = {hx, 21, kSearchWidth, 20};
    l.list = {0, kHeader, width, height - kHeader - kFooter};
    const int gx = (width - 308) / 2;
    const int gy = height - kFooter + (kFooter - 44) / 2;  // H - 52
    l.play = {gx, gy, 150, 20};
    l.create = {gx + 158, gy, 150, 20};
    l.edit = {gx, gy + 24, 71, 20};
    l.remove = {gx + 79, gy + 24, 71, 20};
    l.recreate = {gx + 158, gy + 24, 71, 20};
    l.back = {gx + 237, gy + 24, 71, 20};
    return l;
}

bool worldMatchesFilter(const LevelSummary& s, const std::string& filter) {
    if (filter.empty()) return true;
    const std::string f = toLower(filter);
    return toLower(s.displayName()).find(f) != std::string::npos || toLower(s.id).find(f) != std::string::npos;
}

void openNewWorld(ScreenNavigator& navigator, ScreenServices& services) {
    NewWorldSettings fresh;
    fresh.name = services.language.get("selectWorld.newWorld");
    navigator.push(std::make_unique<ConsoleCreateWorldScreen>(navigator, services, fresh, [&services](const std::string& folder) {
        if (services.startWorld) services.startWorld(folder);
    }));
}

void openPlayGameTab(ScreenNavigator& navigator, ScreenServices& services, int tab, bool instead) {
    if (instead) navigator.pop();
    if (tab < 2) {
        navigator.push(std::make_unique<SelectWorldScreen>(navigator, services, tab));
    } else if (services.options.skipMultiplayerWarning) {
        navigator.push(std::make_unique<JoinMultiplayerScreen>(navigator, services));
    } else {
        navigator.push(std::make_unique<SafetyScreen>(navigator, services));
    }
}

Rect playGameList(int width, int height) {
    if (secondScreen.roomy()) return {0, 36, width, height - 36 - 12};  // (the tabs along the top edge)
    return {0, 32, width, height - 32 - 8};
}
int playGameRowWidth(int width) { return std::min(270, width - 2 * ScrollList::kConsolePad - 4); }

SelectWorldScreen::SelectWorldScreen(ScreenNavigator& navigator, ScreenServices& services, int tab)
    : Screen(navigator), services_(services), tab_(tab) {
    startScan();
}

SelectWorldScreen::~SelectWorldScreen() {
    if (scan_.valid()) scan_.wait();  // never leave a scan running against a destroyed screen
}

void SelectWorldScreen::startScan() {
    const std::filesystem::path dir = savesDir();
    scan_ = std::async(std::launch::async, [dir]() -> ScanResult { return scanWorlds(dir); });
}

void SelectWorldScreen::pollScan() {
    if (!scan_.valid() || scan_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    ScanResult result = scan_.get();
    if (!result) {
        falcon::log::line("could not read the saves folder %s\n", savesDir().string().c_str());
        loaded_ = true;  // show an empty list rather than loading forever
        levels_.clear();
    } else {
        levels_.clear();
        for (LevelSummary& summary : *result) levels_.push_back(std::make_shared<const LevelSummary>(std::move(summary)));
        loaded_ = true;
        if (levels_.empty() && !(consoleStyle && tab_ == 1)) {  // (the Create tab is where that leads: it stays)
            // No worlds at all: like the game, go straight to Create New World. Cancelling it leaves for the
            // title screen (this screen is replaced, not kept underneath); making a world plays it.
            navigator_.pop();
            const auto play = [&services = services_](const std::string& folder) {
                if (services.startWorld) services.startWorld(folder);
            };
            if (handheld) openNewWorld(navigator_, services_);
            else if (consoleStyle) navigator_.push(std::make_unique<SelectWorldScreen>(navigator_, services_, 1));  // (LCE: the Create tab)
            else navigator_.push(std::make_unique<CreateWorldScreen>(navigator_, services_, play));
            return;
        }
    }
    fillEntries();
    selectAfterScan_.clear();  // done: this scan had the chance to find the new world
}

void SelectWorldScreen::openCreateWorld(std::optional<NewWorldSettings> like) {
    const auto created = [this](const std::string& folder) {
        selectAfterScan_ = folder;
        startScan();
        if (services_.startWorld) services_.startWorld(folder);  // (the game plays a world as soon as it is made; a world Falcon made is always one it can open)
    };
    if (consoleStyle) {
        NewWorldSettings fresh;
        fresh.name = text("selectWorld.newWorld");
        navigator_.push(std::make_unique<ConsoleCreateWorldScreen>(navigator_, services_, like ? std::move(*like) : fresh, created));
        return;
    }
    auto screen = std::make_unique<CreateWorldScreen>(navigator_, services_, created);
    if (like) screen->preset(std::move(*like));
    navigator_.push(std::move(screen));
}

void SelectWorldScreen::recreateSelected() {
    const LevelSummary* s = selectedSummary();
    if (s == nullptr || !s->canRecreate()) return;
    if (auto settings = readWorldSettings(savesDir() / pathFromUtf8(s->id))) openCreateWorld(std::move(settings));
    else falcon::log::line("cannot re-create world '%s': level.dat cannot be read\n", s->id.c_str());
}

void SelectWorldScreen::editSelected() {
    const LevelSummary* s = selectedSummary();
    if (s == nullptr || !s->canEdit()) return;
    EditWorldScreen::Actions actions;
    actions.changed = [this] { startScan(); };
    navigator_.push(std::make_unique<EditWorldScreen>(navigator_, services_, s->id, s->displayName(), std::move(actions)));
}

const LevelSummary* SelectWorldScreen::selectedSummary() const {
    if (list_ == nullptr) return nullptr;
    const int index = list_->selectedIndex();
    return index >= 0 && index < static_cast<int>(shown_.size()) ? shown_[static_cast<std::size_t>(index)].get() : nullptr;
}

void SelectWorldScreen::fillEntries() {
    if (list_ == nullptr || (consoleStyle && tab_ == 1)) return;  // (the Create tab's one row stays)
    const LevelSummary* previous = selectedSummary();
    const std::string keepId = previous != nullptr ? previous->id : std::string();

    list_->clearEntries();
    shown_.clear();
    footWorld_ = nullptr, footLeft_.clear(), footRight_.clear();
    if (!loaded_) {
        list_->addEntry<LoadingEntry>(services_.language.get("selectWorld.loading_list"), width_);
    } else {
        for (const auto& summary : levels_) {
            if (!worldMatchesFilter(*summary, filter_)) continue;
            shown_.push_back(summary);
            list_->addEntry<WorldEntry>(summary, services_.language, [this](const std::string& id) {
                for (std::size_t i = 0; i < shown_.size(); ++i) {
                    if (shown_[i]->id == id) list_->select(static_cast<int>(i));
                }
                joinSelected();
            });
        }
        // The same world stays selected across a refresh or a filter change.
        for (std::size_t i = 0; i < shown_.size(); ++i) {
            if (!keepId.empty() && shown_[i]->id == keepId) list_->setSelectedIndex(static_cast<int>(i));
        }
        // A world that was just created is selected as soon as a scan has found it (pollScan() forgets
        // it after that scan; a rebuild of the screen before then must not lose it).
        if (!selectAfterScan_.empty()) {
            for (std::size_t i = 0; i < shown_.size(); ++i) {
                if (shown_[i]->id == selectAfterScan_) list_->setSelectedIndex(static_cast<int>(i));
            }
        }
    }
    updateButtons();
}

void SelectWorldScreen::updateButtons() {
    if (play_ == nullptr) return;
    const LevelSummary* s = selectedSummary();
    if (s == nullptr) {
        play_->setMessage(services_.language.get("selectWorld.select"));
        play_->active = edit_->active = delete_->active = recreate_->active = false;
        return;
    }
    play_->setMessage(services_.language.get(s->primaryActionKey()));
    play_->active = s->primaryActionActive();
    edit_->active = s->canEdit();
    recreate_->active = s->canRecreate();
    delete_->active = s->canDelete();
}



void SelectWorldScreen::joinSelected() {
    const LevelSummary* s = selectedSummary();
    if (s == nullptr || !s->primaryActionActive()) return;
    if (!services_.startWorld) return;
    const std::string folder = s->id;
    const auto info = readLevelInfo(savesDir() / pathFromUtf8(folder));
    if (!info) {
        falcon::log::line("cannot open world '%s': level.dat cannot be read\n", folder.c_str());
        return;
    }
    if (info->madeByFalcon) {
        services_.startWorld(folder);
        return;
    }
    if (!info->oldVersion.empty()) {
        navigator_.push(std::make_unique<ConfirmScreen>(
            navigator_, "Upgrade this Minecraft world?",
            "It was last played in Minecraft " + info->oldVersion + ". Opening it here makes it a world of " + std::string(kCurrentVersionName) + ": " + info->oldVersion + " cannot open it afterwards. Copy its folder first if you want to keep the old one.",
            "Upgrade and Play", services_.language.get("gui.cancel"), [this, folder](bool yes) {
                if (yes) services_.startWorld(folder);
            }));
        return;
    }
    if (!info->fromGame) {
        navigator_.push(std::make_unique<ConfirmScreen>(navigator_, "This Minecraft world cannot be opened", info->unreadable + " Nothing in it was changed.", services_.language.get("gui.done"),
                                                        services_.language.get("gui.cancel"), [](bool) {}));
        return;
    }
    services_.startWorld(folder);
}

void SelectWorldScreen::deleteSelected() {
    const LevelSummary* s = selectedSummary();
    if (s == nullptr || !s->canDelete()) return;
    const std::string id = s->id;
    const Language& lang = services_.language;
    navigator_.push(std::make_unique<ConfirmScreen>(
        navigator_, lang.get("selectWorld.deleteQuestion"),
        formatLanguageString(lang.get("selectWorld.deleteWarning"), {s->displayName()}),
        lang.get("selectWorld.deleteButton"), lang.get("gui.cancel"), [this, id](bool yes) {
            if (yes && !deleteWorld(savesDir(), id)) falcon::log::line("could not delete world '%s'\n", id.c_str());
            startScan();  // the old rows stay until the new scan arrives, like the game
        }));
}

// LCE's Save Options.
void SelectWorldScreen::openSaveOptions() {
    const LevelSummary* s = selectedSummary();
    if (s == nullptr) return;
    std::vector<ConsoleDialog::Item> items = {{text("gui.cancel"), nullptr}};
    const std::filesystem::path dir = savesDir() / pathFromUtf8(s->id);
    if (s->canEdit()) items.push_back({"Rename Save", [this, dir, name = s->displayName()] {
        const auto typed = std::make_shared<std::string>(name);
        auto ask = std::make_unique<ConsoleDialog>(navigator_, "Rename Save", "Enter the new name for this save.", std::vector<ConsoleDialog::Item>{
            {text("gui.cancel"), nullptr}, {"OK", [this, dir, typed] {
                if (!renameWorld(dir, *typed)) falcon::log::line("could not rename world '%s'\n", utf8FromPath(dir.filename()).c_str());
                startScan();
            }, true}});
        ask->setBox(typed);
        navigator_.push(std::move(ask));
    }});
    items.push_back({"Delete", [this] { deleteSelected(); }});
    if (s->canEdit()) items.push_back({"Copy Save", [this, id = s->id] {
        navigator_.push(std::make_unique<WaitDialog>(navigator_, "Copy Save", "Copying the save game. Please do not turn off the console.",
                                                     std::async(std::launch::async, [saves = savesDir(), id] { return copyWorld(saves, id); }), [this](bool good) {
                                                         startScan();
                                                         if (!good) navigator_.push(std::make_unique<ConsoleDialog>(navigator_, "Copy Save", "The save game could not be copied. There may not be enough free space.", std::vector<ConsoleDialog::Item>{{"OK", nullptr}}));
                                                     }));
    }});
    navigator_.push(std::make_unique<ConsoleDialog>(navigator_, "Save Options", "What would you like to do with this save game?", std::move(items)));
}

void SelectWorldScreen::init() {
    if (consoleStyle) {  // LCE's Play Game: the tabs over a panel of rows; A opens a row, 2 offers to delete it
        const Rect r = playGameList(width_, height_);
        const int foot = tab_ == 0 ? kConsoleFoot + 3 : 0;
        list_ = &addWidget<ScrollList>(r.x, r.y, r.width, r.height - foot, kPlayGameRowHeight, playGameRowWidth(width_), ScrollList::ScrollbarPlacement::RightOfRow,
                                       /*shrinkRowsWhenScrollable=*/false, /*selectable=*/true);
        list_->consoleFoot = foot;
        if (!handheld) addConsoleTabs(list_->consoleFrame(), {"Load", "Create", "Join"}, tab_,
                       [this](int tab) { openPlayGameTab(navigator_, services_, tab); });
        if (tab_ == 1) {
            list_->addEntry<LabelEntry>(kPlayGameRowHeight, text("selectWorld.create"), "block/grass_block_side.png", [this] { openCreateWorld(); });
            return;
        }
        list_->onActivate = [this](int index) {
            const auto world = index >= 0 && index < static_cast<int>(shown_.size()) ? shown_[static_cast<std::size_t>(index)] : nullptr;
            if (world == nullptr || !world->primaryActionActive()) return;
            services_.worldChanges = {};
            if (!world->canEdit()) return joinSelected();  // (nothing about it can be read or changed first)
            navigator_.push(std::make_unique<LoadSaveScreen>(navigator_, services_, world, [this] { joinSelected(); }));
        };
        list_->onOptions = [this](int) { openSaveOptions(); };
        fillEntries();
        return;
    }
    const std::string title = text("selectWorld.title");
    const SelectWorldLayout l = computeSelectWorldLayout(width_, height_, font().width(title));

    addLabel(title, l.title.x, l.title.y);
    auto& search = addEditBox(l.search, text("gui.selectWorld.search"));
    search.setText(filter_);
    search.onChange = [this](const std::string& text) {
        filter_ = text;
        fillEntries();
    };

    list_ = &addWidget<ScrollList>(l.list.x, l.list.y, l.list.width, l.list.height, kRowHeight, kRowWidth,
                                   ScrollList::ScrollbarPlacement::RightOfRow,
                                   /*shrinkRowsWhenScrollable=*/false, /*selectable=*/true);
    list_->onSelectionChanged = [this](int) { updateButtons(); };
    list_->onActivate = [this](int) { joinSelected(); };

    play_ = &addButton(text("selectWorld.select"), l.play, [this] { joinSelected(); });
    addButton(text("selectWorld.create"), l.create, [this] { openCreateWorld(); });
    edit_ = &addButton(text("selectWorld.edit"), l.edit, [this] { editSelected(); });
    delete_ = &addButton(text("selectWorld.delete"), l.remove, [this] { deleteSelected(); });
    recreate_ = &addButton(text("selectWorld.recreate"), l.recreate, [this] { recreateSelected(); });
    addButton(text("gui.back"), l.back, [this] { onClose(); });

    fillEntries();
    setFocus(&search);  // the search box has the initial focus
}

void SelectWorldScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    pollScan();
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    Screen::render(graphics, mouseX, mouseY, time);
    if (handheld) consoleTitle(graphics, "Load Existing World", width_);
    if (!consoleStyle || tab_ != 0 || list_ == nullptr) return;
    // The panel's foot: the world pointed at, its folder, when it was last played and its game mode.
    int at = -1;
    for (std::size_t i = 0; i < shown_.size() && list_->contains(mouseX, mouseY); ++i) {
        const Rect row = list_->entryRect(i);
        if (mouseY >= row.y && mouseY < row.y + row.height) at = static_cast<int>(i);
    }
    const LevelSummary* s = at >= 0 ? shown_[static_cast<std::size_t>(at)].get() : nullptr;
    if (s != footWorld_) {  // (worked out once a world, not every frame)
        footWorld_ = s;
        footLeft_ = s != nullptr ? levelIdLine(*s) : std::string();
        const auto segments = s != nullptr ? levelInfoSegments(*s, services_.language) : std::vector<InfoSegment>();
        footRight_ = segments.empty() ? std::string() : segments[0].text;
    }
    const Rect f = list_->consoleFrame();
    const int y = f.y + f.height - kConsoleFoot - 5, right = f.x + f.width - 10 - graphics.textWidth(footRight_);
    consoleWell(graphics, f.x + 6, y, f.width - 12, kConsoleFoot);
    graphics.textIn(footLeft_, static_cast<float>(f.x + 10), static_cast<float>(y + 3), right - f.x - 16, kWhite, true);
    graphics.text(footRight_, static_cast<float>(right), static_cast<float>(y + 3), kWhite);
}

}  // namespace falcon
