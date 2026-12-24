#pragma once

#include "falcon/game/screen_services.hpp"
#include "falcon/ui/screen.hpp"
#include "falcon/ui/scroll_list.hpp"

#include <string>
#include <vector>

namespace falcon {

// Who plays (the console look only): the accounts on the card, nobody, and Add Account, which tells how. A picks one, 2 removes it from the card.
// The list of servers, which opens this, takes the choice over (useAccount).
class AccountsScreen : public Screen {
public:
    AccountsScreen(ScreenNavigator& navigator, ScreenServices& services) : Screen(navigator), services_(services) {}
    [[nodiscard]] const char* prompts() const override { return services_.accounts->list().empty() ? "A Select|B Back" : "A Select|B Back|2 Remove"; }
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    void choose(const std::string& uuid);
    void askRemove(int index);

    ScreenServices& services_;
    std::vector<net::Accounts::Who> shown_;  // the first rows
};

// How an account gets onto the card: with Firecrest Builder, on a PC.
class AddAccountScreen : public Screen {
public:
    AddAccountScreen(ScreenNavigator& navigator, ScreenServices&) : Screen(navigator) {}
    void render(GuiGraphics& graphics, int mouseX, int mouseY, const FrameTime& time) override;

protected:
    void init() override;

private:
    [[nodiscard]] Rect panel() const { return {width_ / 2 - 130, height_ / 2 - 92, 260, 184}; }
    std::vector<std::vector<std::string>> steps_;  // each wrapped
};

}  // namespace falcon
