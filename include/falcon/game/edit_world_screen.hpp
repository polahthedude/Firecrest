#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"

#include <functional>
#include <string>

namespace falcon {

// The game's EditWorldScreen: the world's name, Reset Icon, Make Backup (into <game dir>/backups), Save and Cancel. The console look's
// list has no Re-Create and Delete buttons of its own, so there they are here too.
class EditWorldScreen : public Screen {
public:
    struct Actions {
        std::function<void()> changed;            // the world on disk was altered: read the list again
        std::function<void()> recreate, remove;  // (the console look's buttons)
    };
    EditWorldScreen(ScreenNavigator& navigator, ScreenServices& services, std::string folder, std::string name, Actions actions)
        : Screen(navigator), services_(services), folder_(std::move(folder)), name_(std::move(name)), actions_(std::move(actions)) {}

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    void save();
    void backUp();

    ScreenServices& services_;
    std::string folder_, name_;
    std::string status_;  // what the last backup came to
    Button* saveButton_ = nullptr;
    Actions actions_;
};

}  // namespace falcon
