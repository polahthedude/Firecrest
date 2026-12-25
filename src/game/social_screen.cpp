#include "falcon/game/social_screen.hpp"

#include "falcon/game/game_session.hpp"
#include "falcon/util/text_util.hpp"

#include <algorithm>
#include <cctype>

namespace falcon {

std::vector<PickListScreen::Row> SocialInteractionsScreen::rows() {
    std::vector<Row> out;
    shown_.clear();
    const net::MultiplayerClient* server = services_.session != nullptr ? services_.session->server() : nullptr;
    if (server == nullptr) return out;
    const auto lower = [](std::string s) {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    const auto& hidden = services_.session->hiddenPlayers_;
    const auto add = [&](const net::Uuid& id, const std::string& name, bool online) {
        const bool isHidden = hidden.count(id) != 0;
        if (id == server->selfId() || (onlyHidden_ && !isHidden) || lower(name).find(lower(search_)) == std::string::npos) return;
        shown_.emplace_back(id, name);
        out.push_back({name, isHidden ? text(online ? "gui.socialInteractions.status_hidden" : "gui.socialInteractions.status_hidden_offline") : std::string()});
    };
    std::vector<net::Uuid> online;
    for (const net::TabEntry& e : server->tabList(1000)) {
        online.push_back(e.id);
        add(e.id, e.name, true);
    }
    for (const auto& [id, name] : hidden) {  // (hidden, and gone since)
        if (std::find(online.begin(), online.end(), id) == online.end()) add(id, name, false);
    }
    return out;
}

std::vector<PickListScreen::Foot> SocialInteractionsScreen::feet() {
    std::vector<Foot> out = {{text("gui.socialInteractions.hide"), [this] { hide(true); }, true},
                             {text("gui.socialInteractions.show"), [this] { hide(false); }, true},
                             {text(onlyHidden_ ? "gui.socialInteractions.tab_all" : "gui.socialInteractions.tab_hidden"), [this] {
                                  onlyHidden_ = !onlyHidden_;
                                  row_ = -1;
                                  relayout();
                              }}};
    if (!consoleStyle) out.push_back({text("gui.done"), [this] { onClose(); }});
    return out;
}

void SocialInteractionsScreen::hide(bool hidden) {
    if (services_.session == nullptr || row_ < 0 || row_ >= static_cast<int>(shown_.size())) return;
    const auto [id, name] = shown_[static_cast<std::size_t>(row_)];
    auto& all = services_.session->hiddenPlayers_;
    if (hidden == (all.count(id) != 0)) return;
    if (hidden) all.emplace(id, name);
    else all.erase(id);
    services_.session->addChatMessage(formatLanguageString(text(hidden ? "gui.socialInteractions.hidden_in_chat" : "gui.socialInteractions.shown_in_chat"), {name}));
    refill();
}

void SocialInteractionsScreen::activated() {
    if (services_.session == nullptr || row_ < 0 || row_ >= static_cast<int>(shown_.size())) return;
    hide(services_.session->hiddenPlayers_.count(shown_[static_cast<std::size_t>(row_)].first) == 0);
}

std::string SocialInteractionsScreen::caption() const {
    const net::MultiplayerClient* server = services_.session != nullptr ? services_.session->server() : nullptr;
    if (server == nullptr) return {};
    const std::size_t n = server->tabList(1000).size();
    return formatLanguageString(text(n == 1 ? "gui.socialInteractions.server_label.single" : "gui.socialInteractions.server_label.multiple"), {services_.session->info().name, std::to_string(n)});
}

EditBox* SocialInteractionsScreen::makeBox(const Rect& at) {
    EditBox& box = addEditBox(at, text("gui.socialInteractions.search_hint"), 16);
    box.setText(search_);
    box.onChange = [this](const std::string& value) {
        search_ = value;
        row_ = -1;
        refill();
    };
    return &box;
}

}  // namespace falcon
