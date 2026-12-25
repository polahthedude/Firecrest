#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/world/inventory.hpp"

#include <nlohmann/json_fwd.hpp>

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

// A server's dialog as the screen reads them. What a custom action carries stays as SNBT text, or its numbers' kinds would be lost on the way back.
[[nodiscard]] nlohmann::json dialogJson(const NbtTag& dialog);

// A dialog (/dialog show): a title, text and items, inputs, and buttons that run a command, open another dialog or copy text. The five kinds the game has: notice,
// confirmation, multi_action, dialog_list and server_links. ponytail: what does not fit goes on a further page ("<" and ">") where the game scrolls.
class DialogScreen final : public Screen {
public:
    DialogScreen(ScreenNavigator& navigator, ScreenServices& services, std::shared_ptr<const nlohmann::json> dialog);
    ~DialogScreen() override;

    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;
    [[nodiscard]] bool shouldCloseOnEsc() const override { return escape_; }
    [[nodiscard]] bool keepsWorldTicking() const override { return !pause_; }
    void onClose() override;

    // What an input's value becomes in a command: its text, and "$(key)" in a template filled with it.
    [[nodiscard]] static std::string fillTemplate(const std::string& text, const std::map<std::string, std::string>& values);

protected:
    void init() override;

private:
    struct Line {
        std::string text;
        int x, y;
        std::uint32_t color;
    };
    struct Picture {
        ItemStack stack;
        int x, y;
        bool decorated;
    };
    void press(const nlohmann::json& action);  // an action button's action, then what comes after it
    [[nodiscard]] std::string words(const nlohmann::json& component) const;  // a text component as legacy text

    ScreenServices& services_;
    std::shared_ptr<const nlohmann::json> dialog_;
    bool escape_ = true, pause_ = true;
    int page_ = 0;
    std::shared_ptr<const nlohmann::json> links_;  // the buttons of the server's links
    std::map<std::string, std::string> values_;  // the inputs, by key, as a command gets them
    std::vector<Line> lines_;
    std::vector<Picture> pictures_;
};

}  // namespace falcon
