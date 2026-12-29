#include "falcon/game/pack_progress_screen.hpp"

#include "falcon/ui/menu_colors.hpp"

#include "falcon/text/text_layout.hpp"
#include "falcon/ui/console_layout.hpp"
#include "falcon/ui/widgets.hpp"

#include <algorithm>

namespace falcon {

Rect PackProgressScreen::panel() const {
    const int w = std::min(280, width_ - 8), h = std::min(108, height_ - 4);
    return {(width_ - w) / 2, (height_ - h) / 2, w, h};
}

void PackProgressScreen::init() {
    const Rect p = panel();
    // ponytail: "Hide" and the lines below are in English only, like the console look's other words of its own
    addButton(done_ ? text("gui.done") : "Hide", {p.x + p.width / 2 - 60, p.y + p.height - 26, 120, 20}, [this] { onClose(); });
}

void PackProgressScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    const PackIcons::Progress now = icons_.progress();
    const bool loading = loading_();
    const bool finished = !loading && (now.stage == PackIcons::Stage::Done || now.stage == PackIcons::Stage::Off || now.stage == PackIcons::Stage::Failed);
    if (finished != done_) {
        done_ = finished;
        doneAt_ = time.millis;
        relayout();
    }
    if (consoleStyle) renderBeneath(graphics, time, 0xA0101010u);
    else ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    const Rect p = panel();
    const std::uint32_t ink = consoleStyle ? 0xFF404040u : 0xFFFFFFFFu;
    if (consoleStyle) consolePanel(graphics, p.x, p.y, p.width, p.height);
    const auto middle = [&](const std::string& s, int y) {
        graphics.text(s, static_cast<float>(p.x + (p.width - graphics.textWidth(s)) / 2), static_cast<float>(y), ink, !consoleStyle);
    };

    std::string line;
    float part = 0.0f;
    if (loading) {
        line = "Loading textures";
    } else if (now.stage == PackIcons::Stage::Making && now.total > 0) {
        line = "Making item icons " + std::to_string(now.done) + " of " + std::to_string(now.total);
        part = static_cast<float>(now.done) / static_cast<float>(now.total);
    } else if (now.stage == PackIcons::Stage::Looking) {
        line = "Looking for item icons";
    } else if (now.stage == PackIcons::Stage::Reading || now.stage == PackIcons::Stage::Making) {
        line = "Reading the items";
    } else if (now.stage == PackIcons::Stage::Failed) {
        line = "Item icons could not be saved";
    } else {
        line = "Done: the pack is ready";
        part = 1.0f;
    }
    middle(text("resourcePack.title"), p.y + 10);
    middle(line, p.y + 28);
    const int bx = p.x + 16, bw = p.width - 32, by = p.y + 44;
    graphics.fill(bx - 1, by - 1, bx + bw + 1, by + 9, consoleStyle ? menuColors.slotDark : 0xFFFFFFFFu);
    graphics.fill(bx, by, bx + bw, by + 8, 0xFF101010u);
    graphics.fill(bx, by, bx + static_cast<int>(part * static_cast<float>(bw)), by + 8, 0xFF58A03Cu);
    if (now.stage == PackIcons::Stage::Failed && !loading) {
        const std::vector<std::string> why = wrapText(font(), now.error, p.width - 16);
        if (!why.empty()) middle(why.front(), by + 14);
    } else if (!done_) {
        middle("You can hide this and keep playing", by + 14);
    } else if (now.missing) {
        middle("Firecrest Builder can make its item icons", by + 14);
    } else if (now.stage == PackIcons::Stage::Done && now.total > 0 && !now.cached) {
        middle(std::to_string(now.total) + " item icons", by + 14);
    }
    Screen::render(graphics, mouseX, mouseY, time);
    if (done_ && leaveWhenDone_ && time.millis - doneAt_ > 3000.0) onClose();
}

}  // namespace falcon
