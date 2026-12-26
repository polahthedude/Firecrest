#pragma once

#include "falcon/audio/music_manager.hpp"
#include "falcon/audio/sound_system.hpp"
#include "falcon/packs/pack_repository.hpp"
#include "falcon/text/font.hpp"
#include "falcon/text/language.hpp"
#include "falcon/game/game_options.hpp"
#include "falcon/game/panorama.hpp"
#include "falcon/net/sign_in.hpp"
#include "falcon/ui/screen.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace falcon {

class GameSession;
class ResourceManager;

// What Load Save changed about a world before it was opened: done to it once it is there.
struct WorldChanges {
    std::optional<int> gameType, difficulty;
    std::optional<bool> commands;
    std::map<std::string, std::string> rules;
};

// Everything the screens share. Screens hold a reference and pass it on to the screens they open.
struct ScreenServices {
    const Language& language;
    const Font& font;
    Panorama& panorama;
    GameOptions& options;
    SoundSystem& sounds;
    MusicManager& music;
    PackRepository& packs;
    // The selected resource packs (GameOptions::resourcePacks) changed: load them. Returns at once;
    // the loading happens in the background.
    std::function<void()> packsChanged;
    // The "the game folder" folder: worlds are in saves/, packs in resourcepacks/.
    std::filesystem::path gameDir;
    // The largest GUI scale the current window can use (the GUI Scale button cycles 0 = Auto .. this).
    std::function<int()> maxGuiScale;
    // The monitor's video modes as "1920x1080@144 (24bit)" (empty when there is no monitor).
    std::function<std::vector<std::string>()> videoModes;
    // The languages the game ships (code, name, region), ordered by code.
    std::vector<LanguageInfo> languages;
    // The world being played, or null in the menus. Menus opened while it is set draw over the world.
    GameSession* session = nullptr;
    // Starts playing the world in this folder of saves/ (the main loop does it between frames).
    std::function<void(const std::string& folder)> startWorld;
    // Leaves the world and goes back to the title screen.
    std::function<void()> quitWorld;
    // Who is playing: the name the chat shows, and the account's uuid (the launcher passes both with --username / --uuid).
    std::string playerName = "Player";
    std::string playerUuid;
    std::string accessToken;  // the account's access token, for servers in online mode (empty when Falcon was not started by the launcher)
    // The accounts on the card; the one that is chosen (AccountsScreen) gives the name, the uuid and the tokens (useAccount).
    std::shared_ptr<net::Accounts> accounts;
    // Joins the server at this address ("host" or "host:port"): the main loop starts the session between frames.
    std::function<void(const std::string& address)> joinServer;
    // The game's own files (assets/ and data/), for menus that read them before a world is open.
    std::filesystem::path dataRoot;
    WorldChanges worldChanges;
    const ResourceManager* resources = nullptr;  // (the game's texts, for the credits)
};

// The name and the uuid of the account that is chosen (call it when that changed).
inline void useAccount(ScreenServices& services) {
    const auto account = services.accounts ? services.accounts->current() : std::nullopt;
    services.playerName = account ? account->name : "Player";
    services.playerUuid = account ? account->uuid : "";
    services.accessToken.clear();
}

// A button handler that opens screen T on top of the current one (T's constructor takes the
// navigator and the services): addButton(text("menu.options"), rect, openScreen<OptionsScreen>(navigator_, services_)).
template <class T>
[[nodiscard]] std::function<void()> openScreen(ScreenNavigator& navigator, ScreenServices& services) {
    return [&navigator, &services] { navigator.push(std::make_unique<T>(navigator, services)); };
}

}  // namespace falcon
