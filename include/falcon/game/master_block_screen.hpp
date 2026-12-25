#pragma once

#include "falcon/game/game_session.hpp"
#include "falcon/ui/screen.hpp"

#include <functional>
#include <map>
#include <string>

namespace falcon {

// CommandBlockEditScreen, StructureBlockEditScreen and JigsawBlockEditScreen: the settings of the block that was clicked. Done hands them back, with what
// else was asked for ("save", "load", "detect", "generate <levels> <keep>").
class MasterBlockScreen final : public Screen {
public:
    using Done = std::function<void(const NbtTag& data, const std::string& block, bool conditional, const std::string& action)>;
    MasterBlockScreen(ScreenNavigator& navigator, GameSession::MasterBlockRequest block, Done done);
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    void initCommand();
    void initStructure();
    void initJigsaw();
    void finish(const std::string& action);
    void field(const char* label, const Rect& r, const char* key, std::size_t longest);
    void toggle(const Rect& r, const char* key);
    void caption(const std::string& words, int x, int y) { captions_.push_back({words, x, y}); }

    struct Caption {
        std::string words;
        int x, y;
    };
    GameSession::MasterBlockRequest block_;
    Done done_;
    std::map<std::string, std::string> values_;  // what the boxes and buttons say, by the data's own names
    std::vector<Caption> captions_;
    std::string title_;
    int levels_ = 0;
    bool keepJigsaws_ = true;
};

}  // namespace falcon
