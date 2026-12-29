#pragma once

#include "falcon/game/pack_textures.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/packs/pack_selection_model.hpp"
#include "falcon/ui/scroll_list.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/game/screen_services.hpp"

#include <memory>
#include <string>
#include <unordered_map>

namespace falcon {

// "Select Resource Packs": Available and Selected lists of packs, a search box, Open Pack Folder
// and Done. Moving packs only changes the selection; applying it to the game's resources is not
// wired up yet.
class PackSelectionScreen : public Screen {
public:
    PackSelectionScreen(ScreenNavigator& navigator, ScreenServices& services);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    // Done / Escape: commit the selection, then go back.
    void onClose() override;

    // What the arrows on a pack row can do. Requests are applied between frames so a row is never
    // rebuilt in the middle of its own click handler.
    enum class Action { Select, Unselect, MoveUp, MoveDown };
    void request(Action action, const std::string& packId);

    void getMore();  // the packs of Modrinth; one that is downloaded there is chosen here
    [[nodiscard]] const PackSelectionModel& model() const { return *model_; }
    [[nodiscard]] ScreenServices& services() { return services_; }
    // The pack's icon as a texture (created on first use); the "unknown pack" icon if it has none.
    [[nodiscard]] const Texture2D& iconTexture(const PackInfo& pack, GuiGraphics& graphics);

    const PackInfo* pointed = nullptr;  // (the console look) the pack the pointer is on, told by its row
    [[nodiscard]] const char* prompts() const override { return prompt_.c_str(); }
    [[nodiscard]] bool shiftDown() const { return navigator_.isShiftDown(); }  // (1 or X, which moves a pack down)

protected:
    void init() override;

private:
    void initConsole();
    [[nodiscard]] Rect consoleFrame() const;
    void applyPending();
    void populate();
    [[nodiscard]] bool matchesFilter(const PackInfo& pack) const;

    ScreenServices& services_;
    std::unique_ptr<PackSelectionModel> model_;
    PackTextures icons_;

    ScrollList* availableList_ = nullptr;
    ScrollList* selectedList_ = nullptr;
    std::string filter_;  // lower-case search text
    bool needsPopulate_ = true;

    struct Pending {
        Action action = Action::Select;
        std::string id;
    };
    std::vector<Pending> pending_;
    std::string focusId_;  // the row to select after the lists are rebuilt
    std::string prompt_ = "B Done";  // what the buttons do to the pack pointed at
};

}  // namespace falcon
