#pragma once

#include "falcon/game/game_options_screen.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// Words wrapped to a width, with the controller's buttons drawn among them: a word that starts with kTipGlyph is one (buttonWords). A '\n' starts a
// new line.
struct GlyphText {
    static constexpr int kLine = 12;
    struct Line {
        std::vector<std::string> words;
        int width = 0;
    };
    std::vector<Line> lines;
    GlyphText() = default;
    GlyphText(const Font& font, std::string_view text, int width);
    // One of the lines, its left end at x.
    void draw(GuiGraphics& graphics, std::size_t line, int x, int y) const;
};

// Help & Options, How To Play (the 3DS's Manual): the topics in a panel.
class HowToPlayScreen : public GameOptionsScreen {
public:
    HowToPlayScreen(ScreenNavigator& navigator, ScreenServices& services) : GameOptionsScreen(navigator, services, handheld ? "Manual" : "How To Play") {}

protected:
    void addOptions() override;
};

// One topic, as many pages as its words take; after the last comes the next topic.
class HowToPlayPage : public Screen {
public:
    HowToPlayPage(ScreenNavigator& navigator, ScreenServices& services, int topic) : Screen(navigator), services_(services), topic_(topic) {}
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool mouseClicked(double x, double y, int button) override;
    bool keyPressed(int key, int mods) override;
    [[nodiscard]] const char* prompts() const override { return last() ? "A Done|B Back" : "A Next Page|B Back"; }

    [[nodiscard]] static int topicCount();
    [[nodiscard]] static const char* topicName(int topic);
    [[nodiscard]] static const char* topicText(int topic);

protected:
    void init() override;

private:
    [[nodiscard]] Rect box() const;
    [[nodiscard]] int perPage() const { return std::max(1, (box().height - 30) / GlyphText::kLine); }
    [[nodiscard]] int pages() const { return (static_cast<int>(text_.lines.size()) + perPage() - 1) / perPage(); }
    [[nodiscard]] bool last() const { return topic_ + 1 >= topicCount() && page_ + 1 >= pages(); }
    void turn(int by);

    ScreenServices& services_;
    int topic_, page_ = 0;
    GlyphText text_;
};

}  // namespace falcon
