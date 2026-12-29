#pragma once

#include "cards.hpp"
#include "game_data.hpp"
#include "game_files.hpp"
#include "http.hpp"
#include "resources.hpp"

#include "falcon/net/sign_in.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace launcher {

struct AppOptions {
    Blob wiiGame, wiiChannel, n3dsGame, tables, pcGame;  // (tables: launcher/tables/GameTables.java, what makes them)
};

// What the app asks of its window. All may be empty (the tests, a build from the command line).
struct AppHooks {
    std::function<void(const std::string&)> emit;  // the whole state as JSON, for the page; any thread
    // A file dialog (the window's thread): "jar", "legacy4j", "pack", "zip", "folder" or "card" (a folder too).
    std::function<std::optional<std::filesystem::path>(const std::string& what)> pick;
    std::function<std::vector<Card>()> cards;  // the SD cards in this PC (cards.hpp); looked at every two seconds, on a thread of its own
};

// Everything the window can ask for: it finds the installed Minecraft, and the player gives the Legacy4J .jar and says where to save. The page sends {"do": "..."} and draws the state it is sent back; the work is done on a thread of its
// own, one thing at a time ("busy").
class App {
public:
    App(HttpClient& http, AppOptions options, AppHooks hooks);
    ~App();

    void start();                             // Minecraft, and the choices of last time
    void handle(const std::string& message, const std::filesystem::path& dropped = {});  // from the page (the window's thread)
    void wait();                              // until the work in hand is done
    [[nodiscard]] nlohmann::json state() const;
    // The command line's: these choices (empty: found, or left out) and the build, here and now. True when it is built.
    struct Choices {
        std::string console = "wii";
        std::filesystem::path legacy4j, jar, output;  // (no output: over Wi-Fi, for the 3DS)
        std::string address;
        bool music = true;
    };
    bool buildNow(const Choices& choices);

private:
    void set(const std::function<void(nlohmann::json&)>& change);
    bool begin(std::function<void()> work);
    void save() const;
    void useLegacy4J(const std::filesystem::path& path);
    void useJar(const std::filesystem::path& path);
    void findMinecraft();
    void build();
    void sendOverWifi(const MenuLook& look, const GameContent& content, const ProgressFn& progress, const std::function<void(const Error&)>& stop);
    void play();  // Firecrest on this PC, with a folder of its own for worlds and settings
    // The pack tabs. `kind` is "resourcepack" or "datapack", as in the state's "packs".
    void lookAtCard(const std::string& kind);
    void searchPacks(const std::string& kind, const std::string& query, int offset);
    void showPack(const std::string& kind, const std::string& id);
    void useCard(const std::filesystem::path& chosen);
    void cardsAre(const std::vector<Card>& cards);  // (the watcher's)
    void addPack(const std::string& kind, const std::string& id, const std::filesystem::path& file = {});  // (from Modrinth, or a .zip of the player's)
    void removePack(const std::string& kind, const std::string& name);
    std::string drawPackIcons(const std::filesystem::path& card, const ProgressFn& progress);  // of the resource packs on it; what to tell the player, if anything
    // The Accounts tab: a file for each on the card, which the game renews itself (falcon/net/sign_in.hpp). Nothing of them stays on this PC.
    [[nodiscard]] std::shared_ptr<falcon::net::Accounts> accountsOnCard();  // (and shows them)
    void addAccount();

    HttpClient& http_;
    AppOptions options_;
    AppHooks hooks_;
    mutable std::mutex mutex_;
    nlohmann::json state_;
    std::optional<GameInstance> instance_;  // (the worker's; the window's thread touches it only while nothing runs)
    std::map<std::string, nlohmann::json> packsKnown_;  // (the worker's) the packs added so far, by their id: "name" on the card, "title", "author", "icon" ...
    std::thread worker_, watcher_;
    std::mutex watchMutex_;
    std::condition_variable watchWake_;
    bool closing_ = false;
    std::atomic<bool> busy_{false}, cancel_{false};
};

}  // namespace launcher
