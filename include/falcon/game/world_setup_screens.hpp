#pragma once

#include "falcon/game/game_options_screen.hpp"
#include "falcon/game/progress_screens.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/world/level_summary.hpp"
#include "falcon/world/new_world.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// The console look's Create World, Load Save and their More Options, as Legacy Console Edition has them: one panel of rows with a slate
// box beside it that says what the row pointed at does. On a second screen (Minecraft: New Nintendo 3DS Edition's way) the same rows are one
// long page under a green button.
namespace falcon {

// Where such a screen's panel and its slate box go; the box is 0 wide where there is no room for one.
struct SetupFrame {
    Rect panel, tip;
};
// `wanted`: how high the panel would like to be; `top`: the first row it may use.
[[nodiscard]] SetupFrame setupFrame(int width, int height, int top, int wanted);

// The resource packs as a strip of pictures, the one that is on in a yellow frame: left and right, or a press, puts on another at once.
class PackStrip : public Widget {
public:
    PackStrip(ScreenServices& services, std::string caption);
    [[nodiscard]] int rowHeight() const override;
    std::function<bool()> stepped;  // whether the D-pad put the pointer on it: then left and right choose, and A does nothing
    bool mouseClicked(double px, double py, int button) override;
    bool keyPressed(int key, int mods) override;
    [[nodiscard]] const PackInfo* current() const;  // the pack that is on (the uppermost of several)
    [[nodiscard]] const Texture2D& picture(const PackInfo& pack, GuiGraphics& graphics);

protected:
    void renderContents(GuiGraphics& graphics) override;

private:
    [[nodiscard]] int side() const;
    [[nodiscard]] int shown() const;
    void choose(int index);

    ScreenServices& services_;
    std::string caption_;
    std::vector<std::string> ids_;  // the game's own look first
    int at_ = 0, first_ = 0;
    std::map<std::string, Texture2D> pictures_;  // (of those that have been in sight)
};

// What Create World and Load Save share.
class WorldSetupScreen : public GameOptionsScreen {
public:
    using GameOptionsScreen::GameOptionsScreen;
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    [[nodiscard]] Rect panelRect() const override;
    [[nodiscard]] Rect tipRect() const override;
    void renderTip(GuiGraphics& graphics, const Rect& r, const std::string& tip) override;  // (the pack, while nothing else is pointed at)
    void addAround() override;
    void addPackStrip();
    void addWide(std::string label, std::function<void()> press);  // a button the panel's width
    [[nodiscard]] virtual const char* goLabel() const = 0;         // the button that does it: the last row, or the green one over the page
    virtual void go() = 0;
    std::unique_ptr<CycleButton> modeSlider(std::vector<std::string> modes, int now, std::function<void(int)> change);
    std::unique_ptr<CycleButton> difficultySlider(int now, std::function<void(int)> change);

private:
    [[nodiscard]] SetupFrame frame() const;
    PackStrip* strip_ = nullptr;
};

class ConsoleCreateWorldScreen : public WorldSetupScreen {
public:
    using Created = std::function<void(const std::string& folder)>;
    ConsoleCreateWorldScreen(ScreenNavigator& navigator, ScreenServices& services, NewWorldSettings settings, Created created)
        : WorldSetupScreen(navigator, services, "selectWorld.create"), settings_(std::move(settings)), created_(std::move(created)) {}

protected:
    void addOptions() override;
    [[nodiscard]] const char* goLabel() const override { return "Create New World"; }
    void go() override;

private:
    NewWorldSettings settings_;
    Created created_;
};

// A press on a world in the Load list: what it is, what may be changed before it is opened, and Load.
class LoadSaveScreen : public WorldSetupScreen {
public:
    // `load` opens it; what was changed here is in ScreenServices::worldChanges by then.
    LoadSaveScreen(ScreenNavigator& navigator, ScreenServices& services, std::shared_ptr<const LevelSummary> world, std::function<void()> load);
    bool focusFirst() override;  // (Load)

protected:
    void addOptions() override;
    [[nodiscard]] const char* goLabel() const override { return "Load"; }
    void go() override;

private:
    std::shared_ptr<const LevelSummary> world_;
    std::function<void()> load_;
    NewWorldSettings settings_, before_;
    int mode_ = 0, modeBefore_ = 0;
    std::optional<Texture2D> picture_;
};

// More Options: World Options (how it is generated: for a world that is there, only shown) and Game Options (its rules).
class WorldMoreScreen : public GameRulesScreen {
public:
    WorldMoreScreen(ScreenNavigator& navigator, ScreenServices& services, NewWorldSettings& settings, bool made)
        : GameRulesScreen(navigator, services, &settings.gameRules), settings_(settings), made_(made), tab_(made ? 1 : 0) {}
    bool keyPressed(int key, int mods) override;
    [[nodiscard]] const char* prompts() const override { return "A Select|B Back|- Next Tab"; }

protected:
    void addOptions() override;
    void addAround() override;
    [[nodiscard]] Rect panelRect() const override;
    [[nodiscard]] Rect tipRect() const override;
    [[nodiscard]] bool showsLogo() const override { return false; }

private:
    void openTab(int tab);
    void addWorldOptions();

    NewWorldSettings& settings_;
    bool made_;
    int tab_;
};

}  // namespace falcon
