#pragma once

#include "falcon/game/world_customize_screens.hpp"
#include "falcon/net/multiplayer_client.hpp"

namespace falcon {

// Social Interactions (its key, on a server): who is there, and whose chat is hidden while this is played.
// ponytail: no Blocked tab and no reporting; both are Mojang's own services.
class SocialInteractionsScreen : public PickListScreen {
public:
    SocialInteractionsScreen(ScreenNavigator& navigator, ScreenServices& services) : PickListScreen(navigator, services, "gui.socialInteractions.title") {}
    [[nodiscard]] bool keepsWorldTicking() const override { return true; }

protected:
    std::vector<Row> rows() override;
    std::vector<Foot> feet() override;
    void activated() override;
    std::string caption() const override;
    EditBox* makeBox(const Rect& at) override;

private:
    void hide(bool hidden);
    std::vector<std::pair<net::Uuid, std::string>> shown_;  // the rows' players
    std::string search_;
    bool onlyHidden_ = false;
};

}  // namespace falcon
