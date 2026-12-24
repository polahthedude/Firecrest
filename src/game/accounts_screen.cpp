#include "falcon/game/accounts_screen.hpp"

#include "falcon/game/select_world_screen.hpp"
#include "falcon/text/text_layout.hpp"
#include "falcon/ui/confirm_screen.hpp"
#include "falcon/ui/widgets.hpp"

namespace falcon {

void AccountsScreen::init() {
    const Rect r = playGameList(width_, height_);
    auto& list = addWidget<ScrollList>(r.x, r.y, r.width, r.height, kPlayGameRowHeight, playGameRowWidth(width_), ScrollList::ScrollbarPlacement::RightOfRow,
                                       /*shrinkRowsWhenScrollable=*/false, /*selectable=*/true);
    list.onOptions = [this](int index) { askRemove(index); };
    shown_ = services_.accounts->list();
    const auto now = services_.accounts->current();
    for (const auto& who : shown_) {
        list.addEntry<LabelEntry>(kPlayGameRowHeight, who.name + (now && now->uuid == who.uuid ? " (playing)" : ""), "item/name_tag.png", [this, id = who.uuid] { choose(id); });
    }
    if (!shown_.empty()) list.addEntry<LabelEntry>(kPlayGameRowHeight, std::string("No account") + (now ? "" : " (playing)"), "item/barrier.png", [this] { choose({}); });
    list.addEntry<LabelEntry>(kPlayGameRowHeight, "Add Account", "item/writable_book.png", openScreen<AddAccountScreen>(navigator_, services_));
}

void AccountsScreen::choose(const std::string& uuid) {
    services_.accounts->choose(uuid);
    onClose();
}

void AccountsScreen::askRemove(int index) {
    if (index < 0 || index >= static_cast<int>(shown_.size())) return;
    const auto who = shown_[static_cast<std::size_t>(index)];
    navigator_.push(std::make_unique<ConfirmScreen>(navigator_, "Remove " + who.name + " from this card?", "You can add the account again with Firecrest Builder. Your worlds stay.", "Remove",
                                                    text("gui.cancel"), [this, who](bool yes) {
                                                        if (!yes) return;
                                                        services_.accounts->remove(who.uuid);
                                                        resize(width_, fullHeight_);
                                                    }));
}

void AccountsScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    Screen::render(graphics, mouseX, mouseY, time);
}

void AddAccountScreen::init() {
    const Rect p = panel();
    steps_.clear();
    for (const char* step : {"Turn the console off and put this SD card in your PC.", "Open Firecrest Builder and go to Accounts.",
                             "Press Add account, sign in to Microsoft in your browser and enter the code you are shown.",
                             "Put the card back and start Firecrest. Choose the account here."}) {
        steps_.push_back(wrapText(font(), step, p.width - 24 - 14));
    }
    addButton("Done", {p.x + 12, p.y + p.height - 30, p.width - 24, 20}, [this] { onClose(); });
}

void AddAccountScreen::render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) {
    ui().drawBackdrop(graphics, width_, height_, time.deltaTicks);
    const Rect p = panel();
    consolePanel(graphics, p.x, p.y, p.width, p.height);
    constexpr std::uint32_t kInk = 0xFF404040u;
    const float left = static_cast<float>(p.x + 12);
    graphics.text("Add Account", left, static_cast<float>(p.y + 10), kInk, false);
    int y = p.y + 26, number = 1;
    for (const auto& step : steps_) {
        graphics.text(std::to_string(number++) + ".", left, static_cast<float>(y), kInk, false);
        for (const std::string& line : step) graphics.text(line, left + 14.0f, static_cast<float>(y), kInk, false), y += 10;
        y += 4;
    }
    Screen::render(graphics, mouseX, mouseY, time);
}

}  // namespace falcon
