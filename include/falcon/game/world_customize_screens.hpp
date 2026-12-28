#pragma once

#include "falcon/game/game_options_screen.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/ui/scroll_list.hpp"
#include "falcon/world/flat_settings.hpp"
#include "falcon/world/new_world.hpp"

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

// A title, a list to pick one row of, and buttons under it; with a text box between the two if asked. What Create World's editors are made of.
class PickListScreen : public Screen {
public:
    PickListScreen(ScreenNavigator& navigator, ScreenServices& services, std::string titleKey) : Screen(navigator), services_(services), titleKey_(std::move(titleKey)) {}
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    struct Row {
        std::string label, right;
    };
    struct Foot {
        std::string label;
        std::function<void()> press;
        bool needsRow = false;  // grey while no row is picked
    };
    void init() override;
    [[nodiscard]] virtual std::vector<Row> rows() = 0;
    [[nodiscard]] virtual std::vector<Foot> feet() = 0;
    virtual void picked() {}      // another row
    virtual void activated() {}   // Enter, or a click in the console look
    [[nodiscard]] virtual std::string caption() const { return {}; }  // over the text box
    [[nodiscard]] virtual EditBox* makeBox(const Rect&) { return nullptr; }
    void refill();
    [[nodiscard]] std::string blockTitle(const std::string& id) const;

    ScreenServices& services_;
    int row_ = -1;

private:
    std::string titleKey_;
    ScrollList* list_ = nullptr;
    std::vector<std::pair<Button*, bool>> buttons_;
    int listTop_ = 33;
};

// Superflat's layers, the top one first, and the way to its presets.
class FlatLayersScreen : public PickListScreen {
public:
    FlatLayersScreen(ScreenNavigator& navigator, ScreenServices& services, FlatSettings settings, std::function<void(const FlatSettings&)> done)
        : PickListScreen(navigator, services, "createWorld.customize.flat.title"), settings_(std::move(settings)), done_(std::move(done)) {}
    void onClose() override;

protected:
    std::vector<Row> rows() override;
    std::vector<Foot> feet() override;

private:
    FlatSettings settings_;
    std::function<void(const FlatSettings&)> done_;
};

class FlatPresetsScreen : public PickListScreen {
public:
    FlatPresetsScreen(ScreenNavigator& navigator, ScreenServices& services, const FlatSettings& now, std::function<void(const FlatSettings&)> use);

protected:
    std::vector<Row> rows() override;
    std::vector<Foot> feet() override;
    void picked() override;
    void activated() override { use(); }
    std::string caption() const override;
    EditBox* makeBox(const Rect& at) override;

private:
    void use();
    std::vector<std::pair<std::string, std::string>> presets_;  // name, text
    std::string text_;
    EditBox* box_ = nullptr;
    std::function<void(const FlatSettings&)> use_;
};

class SingleBiomeScreen : public PickListScreen {
public:
    SingleBiomeScreen(ScreenNavigator& navigator, ScreenServices& services, std::string now, std::function<void(const std::string&)> done);

protected:
    std::vector<Row> rows() override;
    std::vector<Foot> feet() override;
    void picked() override;
    void activated() override { finish(); }
    std::string caption() const override;
    EditBox* makeBox(const Rect& at) override;

private:
    void finish();
    std::vector<std::pair<std::string, std::string>> all_;  // id, title
    std::vector<std::string> shown_;
    std::string now_, search_;
    std::function<void(const std::string&)> done_;
};

// The data packs a new world may begin with (folders and .zip files in <game folder>/datapacks), or the experiments: switches over the settings.
class NewWorldPacksScreen : public GameOptionsScreen {
public:
    NewWorldPacksScreen(ScreenNavigator& navigator, ScreenServices& services, NewWorldSettings& settings, bool experiments)
        : GameOptionsScreen(navigator, services, experiments ? "selectWorld.experiments" : "dataPack.title"), settings_(settings), experiments_(experiments) {}

protected:
    void addOptions() override;

private:
    NewWorldSettings& settings_;  // (Create World's, under this screen)
    bool experiments_;
};

}  // namespace falcon
