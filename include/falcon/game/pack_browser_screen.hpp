#pragma once

#include "falcon/game/game_options_screen.hpp"
#include "falcon/packs/pack_store.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

// "Get More Packs": the packs of Modrinth for this version of the game, searched and listed; a press opens one's page.
// `installed` hears of each file that came, while the screen this one was opened from is still under it.
class PackBrowserScreen : public GameOptionsScreen {
public:
    using Installed = std::function<void(const std::filesystem::path& file)>;
    PackBrowserScreen(ScreenNavigator& navigator, ScreenServices& services, packstore::Kind kind, Installed installed);
    ~PackBrowserScreen() override;

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void addOptions() override;
    [[nodiscard]] ListScreenLayout computeLayout(int titleWidth) const override;

private:
    void searchSoon(double wait) { due_ = now_ + wait, more_ = false; }
    void rebuild();
    void ask();

    packstore::Kind kind_;
    Installed installed_;
    std::string words_;
    packstore::Order order_ = packstore::Order::Best;
    std::vector<packstore::Listing> items_;
    int asked_ = 0, total_ = 0;  // how many were asked for so far (some may have been left out of items_), and how many there are
    std::string error_;
    std::shared_ptr<packstore::Task<packstore::Page>> task_;
    double now_ = 0.0, due_ = 0.0;  // when to ask, -1: nothing to ask  (milliseconds; a little after the last letter was typed)
    bool more_ = false;             // the next page, not a new search
};

// One pack: what it says of itself, its newest file for this version, and the button that fetches it.
class PackPageScreen : public GameOptionsScreen {
public:
    PackPageScreen(ScreenNavigator& navigator, ScreenServices& services, packstore::Kind kind, packstore::Listing pack, PackBrowserScreen::Installed installed);
    ~PackPageScreen() override;

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void addOptions() override;

private:
    void pressed();
    [[nodiscard]] std::string status() const;

    packstore::Kind kind_;
    packstore::Listing pack_;
    PackBrowserScreen::Installed installed_;
    std::shared_ptr<packstore::Task<packstore::File>> looking_;
    packstore::File file_;
    std::shared_ptr<packstore::Task<packstore::Installed>> fetching_;
    std::string error_;
    bool here_ = false;
    Button* button_ = nullptr;
};

}  // namespace falcon
