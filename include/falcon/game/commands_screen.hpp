#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"

#include <functional>
#include <string>
#include <vector>

namespace falcon {

// The console look's commands (in place of typing them in the chat): a panel of rows, each a command with a ">" and what it does
// written under the list. Each opens the on-screen keyboard with the command started and the words that can come next over the keys (one that
// takes nothing more just runs). Opened from the pause menu, or the command key ("/").
class CommandsScreen : public Screen {
public:
    struct Row {
        std::string label;
        std::string about;
        std::function<void()> press;
    };
    CommandsScreen(ScreenNavigator& navigator, ScreenServices& services, std::string title, std::vector<Row> rows)
        : Screen(navigator), services_(services), title_(std::move(title)), rows_(std::move(rows)) {}

    // The list of every command.
    [[nodiscard]] static std::unique_ptr<CommandsScreen> make(ScreenNavigator& navigator, ScreenServices& services);

    bool mouseScrolled(double x, double y, double dy) override;
    bool keyPressed(int key, int mods) override;
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    [[nodiscard]] bool keepsWorldTicking() const override { return true; }

protected:
    void init() override;

private:
    void turn(int by);

    ScreenServices& services_;
    std::string title_;
    std::vector<Row> rows_;
    std::vector<Widget*> buttons_;
    int page_ = 0, pages_ = 1, perPage_ = 1;
    Rect panel_;
};

}  // namespace falcon
