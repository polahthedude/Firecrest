#include "wii.hpp"

#include "util.hpp"

#include <iterator>

namespace launcher {

namespace fs = std::filesystem;

namespace {

constexpr const char* kMeta =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\n"
    "<app version=\"1\">\n"
    "  <name>Firecrest</name>\n"
    "  <coder>Firecrest, based on Falcon</coder>\n"
    "  <version>" FALCON_LAUNCHER_VERSION "</version>\n"
    "  <short_description>A block world for the Wii</short_description>\n"
    "  <long_description>Worlds and settings are kept in sd:/falcon/game. Keep this card in the console while you play.</long_description>\n"
    "</app>\n";

// (one argument a line: ports/wii/game.cpp)
constexpr const char* kArguments = "--assets\nsd:/falcon/data/assets\n--data\nsd:/falcon/data\n--game-dir\nsd:/falcon/game\n";
constexpr const char* kOptions = "renderDistance:3\n";

constexpr const char* kReadme =
    "Firecrest for the Wii\r\n"
    "=====================\r\n\r\n"
    "You need a Wii with the Homebrew Channel, and an SD card of 2 GB or more formatted as FAT32.\r\n\r\n"
    "1. Copy everything in this folder to the root of the SD card (so that the card has the folders \"apps\" and \"falcon\").\r\n"
    "2. Put the card in the Wii, start the Homebrew Channel, and choose Firecrest.\r\n\r\n"
    "Your worlds and settings are in falcon/game on the card. Building again and copying over it keeps them, but copy that folder\r\n"
    "somewhere safe from time to time.\r\n\r\n"
    "This folder holds files from your own copy of the game (and of the Legacy4J mod, if you chose it). It is for you: do not pass it on.\r\n";
constexpr const char* kReadmeChannel =
    "\r\nA channel on the Wii Menu (optional)\r\n"
    "------------------------------------\r\n"
    "wad/Firecrest.wad is a small channel that starts the game from the card, so the card stays in the console. Install it with a WAD\r\n"
    "manager (for example YAWM ModMii Edition) running on a cIOS or a patched IOS. Installing WADs changes the console's own memory:\r\n"
    "have a NAND backup and BootMii or Priiloader first. The game itself does not need it.\r\n";

PackageFile text(std::string name, const std::string& content, bool keep = false) { return {std::move(name), std::vector<unsigned char>(content.begin(), content.end()), {}, keep}; }

}  // namespace

Result<std::vector<PackageFile>> wiiPackage(const WiiInput& input, const GameContent& content, const fs::path& work, HttpClient& http, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<std::vector<PackageFile>>;
    if (input.game.empty()) return R::fail("game", "The Wii's program is missing from this builder.");
    std::vector<PackageFile> files;
    files.push_back({"apps/falcon_game/boot.dol", std::vector<unsigned char>(input.game.data, input.game.data + input.game.size), {}, false});
    files.push_back(text("apps/falcon_game/meta.xml", kMeta));
    files.push_back(text("falcon/args.txt", kArguments, true));
    files.push_back(text("falcon/game/falcon_options.txt", kOptions, true));

    auto data = gameDataFiles(input.look, content, work, progress, cancel);
    if (!data) return R::fail(data.error);
    files.insert(files.end(), std::make_move_iterator(data->begin()), std::make_move_iterator(data->end()));

    // ---- the channel ----
    // (Its certificates come from Nintendo's server: without them the game goes on the card all the same, and the page says that the channel is missing.)
    if (progress) progress({"Making the Wii Menu channel", 0, 0});
    bool channel = false;
    if (const auto certificates = wiiCertificates(http, work); !certificates) {
        logLine("no channel: " + certificates.error.message);
    } else {
        auto wad = channelWad(input.channel, *certificates);
        if (!wad) return R::fail(wad.error);
        files.push_back({kChannelFile, std::move(*wad), {}, false});
        channel = true;
    }
    files.push_back(text("README.txt", std::string(kReadme) + (channel ? kReadmeChannel : "")));
    return R::success(std::move(files));
}

}  // namespace launcher
