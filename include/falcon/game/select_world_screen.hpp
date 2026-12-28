#pragma once

#include "falcon/ui/rect.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/ui/scroll_list.hpp"
#include "falcon/world/level_summary.hpp"
#include "falcon/world/new_world.hpp"

#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

struct SelectWorldLayout {
    Rect title;
    Rect search;
    Rect list;
    Rect play;
    Rect create;
    Rect edit;
    Rect remove;
    Rect recreate;
    Rect back;
};

// SelectWorldScreen's geometry: header 49 (title, search box), footer 60 (two rows of buttons).
[[nodiscard]] SelectWorldLayout computeSelectWorldLayout(int width, int height, int titleWidth);

// Whether `filter` matches a world: a case-insensitive substring of its name or its folder name.
[[nodiscard]] bool worldMatchesFilter(const LevelSummary& summary, const std::string& filter);

// The Singleplayer menu ("Select World"): the worlds in <game dir>/saves, newest first, a search
// box, and the Play / Create / Edit / Delete / Re-Create / Back buttons. The folder is scanned on
// a background thread; the list shows "Loading World List" until it is done.
class SelectWorldScreen : public Screen {
public:
    // `tab` is the console look's Play Game tab: 0 Load (the worlds), 1 Create.
    SelectWorldScreen(ScreenNavigator& navigator, ScreenServices& services, int tab = 0);
    ~SelectWorldScreen() override;
    [[nodiscard]] const char* prompts() const override {
        if (handheld) return tab_ == 0 ? "A Select|B Back|2 Save Options" : "A Select|B Back";  // (it has no tabs)
        return tab_ == 0 ? "A Select|B Back|2 Save Options|- Next Tab" : "A Select|B Back|- Next Tab";
    }

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    using ScanResult = std::optional<std::vector<LevelSummary>>;

    void startScan();
    void pollScan();
    void fillEntries();
    void updateButtons();
    [[nodiscard]] const LevelSummary* selectedSummary() const;
    void joinSelected();
    void deleteSelected();
    // Opens Create New World; when a world was made the list is read again and that world is selected.
    void openCreateWorld(std::optional<NewWorldSettings> like = std::nullopt);
    void editSelected();
    void openSaveOptions();
    void recreateSelected();
    [[nodiscard]] std::filesystem::path savesDir() const { return services_.gameDir / "saves"; }

    ScreenServices& services_;
    int tab_ = 0;
    std::future<ScanResult> scan_;
    std::vector<std::shared_ptr<const LevelSummary>> levels_;  // the newest finished scan
    bool loaded_ = false;
    std::vector<std::shared_ptr<const LevelSummary>> shown_;   // levels_ after the filter = list rows
    std::string filter_;
    std::string selectAfterScan_;  // a world just created: selected once the next scan has found it

    ScrollList* list_ = nullptr;
    const LevelSummary* footWorld_ = nullptr;  // the console look's line at the panel's foot: the world it is about, and its two ends
    std::string footLeft_, footRight_;
    Button* play_ = nullptr;
    Button* edit_ = nullptr;
    Button* delete_ = nullptr;
    Button* recreate_ = nullptr;
};

// The console look's Play Game screen: Load (0), Create (1) or Join (2), in place of the one showing.
// (`instead` false: on top of it)
void openPlayGameTab(ScreenNavigator& navigator, ScreenServices& services, int tab, bool instead = true);
// Create New World, played as soon as it is made.
void openNewWorld(ScreenNavigator& navigator, ScreenServices& services);
// The panel the Play Game tabs sit on, for a screen of this size: the list's rectangle.
[[nodiscard]] Rect playGameList(int width, int height);
[[nodiscard]] int playGameRowWidth(int width);
constexpr int kPlayGameRowHeight = 30;  // LCE's rows: a picture and a name

}  // namespace falcon
