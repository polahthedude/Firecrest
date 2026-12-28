#pragma once

#include "falcon/game/pack_icons.hpp"
#include "falcon/ui/screen.hpp"

#include <functional>
#include <string>

namespace falcon {

// What is being done for the resource packs just picked: the textures loading, the item pictures being made (a bar and a count), and
// "done" at the end. B (or the button) puts it away and the work goes on behind the game; the pack itself is on as soon as its
// textures are.
class PackProgressScreen : public Screen {
public:
    // `loading`: the textures are still being read (ResourceReloader::busy). `ticking`: the world under it goes on (a server's).
    // `leaveWhenDone`: nobody opened it (a server sent the pack), so it goes by itself a moment after it is done.
    PackProgressScreen(ScreenNavigator& navigator, const PackIcons& icons, std::function<bool()> loading, bool ticking, bool leaveWhenDone)
        : Screen(navigator), icons_(icons), loading_(std::move(loading)), ticking_(ticking), leaveWhenDone_(leaveWhenDone) {}

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    [[nodiscard]] bool keepsWorldTicking() const override { return ticking_; }
    [[nodiscard]] const char* prompts() const override { return done_ ? "A Select|B Done" : "A Select|B Hide"; }

protected:
    void init() override;

private:
    [[nodiscard]] Rect panel() const;

    const PackIcons& icons_;
    std::function<bool()> loading_;
    bool ticking_;
    bool leaveWhenDone_;
    bool done_ = false;
    double doneAt_ = 0.0;
};

}  // namespace falcon
