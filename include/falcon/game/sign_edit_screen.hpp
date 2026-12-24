#pragma once

#include "falcon/render/block_entity_quads.hpp"
#include "falcon/ui/screen.hpp"

#include <array>
#include <functional>
#include <string>

namespace falcon {

// AbstractSignEditScreen (SignEditScreen, HangingSignEditScreen): the sign's board drawn large with its four lines, a caret on the line being
// written; Up goes a line back, Down / Enter / Tab a line on; a line never grows wider than the sign. Done (or Escape) hands the lines back.
class SignEditScreen final : public Screen {
public:
    using Done = std::function<void(const std::array<std::string, 4>&)>;
    SignEditScreen(ScreenNavigator& navigator, const SignSideText& text, bool hanging, bool wall, std::string wood, Done done);

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    bool keyPressed(int key, int mods) override;
    void charTyped(unsigned int codePoint) override;
    [[nodiscard]] bool wantsAllKeys() const override { return true; }
    void onClose() override;
    bool focusFirst() override;  // the console look: the on-screen keyboard at once

protected:
    void init() override;

private:
    [[nodiscard]] int lineWidth(const std::u32string& line) const;
    SignSideText text_;
    std::array<std::u32string, 4> lines_;
    bool hanging_;
    bool wall_;
    std::string wood_;
    Done done_;
    int line_ = 0;
    std::size_t caret_ = 0;
    bool finished_ = false;
    bool keyboardShown_ = false;
};

}  // namespace falcon
