#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/ui/screen.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

class ResourceManager;

// One line of the scroll: centred in the window or from its left edge.
struct CreditsLine {
    StyledText text;
    bool centred = false;
    std::vector<std::pair<int, int>> scrambled;  // (span, byte) of each letter of the poem's scrambled words
};

// The lines of the end poem, the credits and the post-credits, from the text of texts/end.txt, credits.json and postcredits.txt (any may
// be empty), wrapped by `measure`; the poem names `player`.
[[nodiscard]] std::vector<CreditsLine> endCreditsLines(const TextMeasure& measure, const std::string& poem, const std::string& credits,
                                                       const std::string& after, const std::string& player);

// The scroll after leaving the End (the game's WinScreen). It runs by itself; holding the button (mouse, A) or Space hurries it, Escape
// (B) skips it. `done` is called once, when it has run out or been skipped, and then the screen closes itself.
class EndScreen : public Screen {
public:
    EndScreen(ScreenNavigator& navigator, ScreenServices& services, const ResourceManager& resources, std::function<void()> done, bool creditsAlone = false)
        : Screen(navigator), services_(services), resources_(resources), done_(std::move(done)), creditsAlone_(creditsAlone) {}

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    void mouseReleased(double x, double y, int button) override;
    bool keyPressed(int key, int mods) override;
    void keyReleased(int key, int mods) override;
    void onClose() override;
    [[nodiscard]] bool staysOnFirst() const override { return true; }
    [[nodiscard]] const char* prompts() const override { return "A Faster|B Skip"; }

protected:
    void init() override;

private:
    ScreenServices& services_;
    const ResourceManager& resources_;
    std::function<void()> done_;
    bool creditsAlone_;  // (Help & Options, Credits: without the poem)
    std::vector<CreditsLine> lines_;
    double scroll_ = 0.0;  // GUI pixels scrolled
    double scramble_ = 0.0;
    std::uint32_t seed_ = 1;
    bool held_ = false, space_ = false;
};

}  // namespace falcon
