#include "wii.hpp"

#include "legacy4j.hpp"
#include "util.hpp"

#include "icon_baker.hpp"

#include "falcon/world/block_outlines.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/recipes.hpp"

#include <set>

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
constexpr const char* kOptions = "renderDistance:3\nsimulationDistance:5\n";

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

    // ---- made here once, because the Wii would take minutes over it ----
    if (progress) progress({"Drawing the item icons", 0, 0});
    const fs::path cache = work / "cache";
    const falcon::BakedIcons icons = falcon::bakeIcons(content.root, cache, input.pictures);
    if (icons.file.empty()) return R::fail("prepare", "The item icons could not be made (" + icons.error + ").");
    if (cancel.load()) return R::fail("cancelled", "Cancelled.");
    files.push_back({"falcon/icons.bin", icons.file, {}, false});
    if (progress) progress({"Preparing blocks and recipes", 0, 0});
    std::string error;
    const auto blocks = falcon::BlockRegistry::loadFromGameData(content.root, cache, error);
    const auto items = blocks ? falcon::ItemRegistry::loadFromGameData(content.root, cache, blocks.get(), error) : nullptr;
    if (!items || !falcon::CollisionShapes::loadFromGameData(content.root, cache, *blocks, error) || !falcon::BlockOutlines::loadFromGameData(content.root, cache, *blocks, error) ||
        !falcon::RecipeManager::loadFromGameData(content.root, cache, *items, error)) {
        return R::fail("prepare", "The blocks and recipes could not be prepared (" + error + ").");
    }
    for (const char* name : {"blocks", "collision", "items", "outlines", "recipes"}) {
        const fs::path file = cache / (std::string(name) + ".cache");
        std::error_code ec;
        if (!fs::is_regular_file(file, ec)) return R::fail("disk", "Cannot write to " + narrow(cache.wstring()) + " (is the disk full?).");
        files.push_back({"falcon/game/falcon_cache/" + std::string(name) + ".cache", {}, file, false});
    }
    for (const char* name : {"blocks", "collision"}) files.push_back({"falcon/cache/" + std::string(name) + ".cache", {}, cache / (std::string(name) + ".cache"), false});

    for (PackageFile& f : menuSoundFiles(input.sounds)) files.push_back(std::move(f));

    // ---- the channel ----
    if (input.key) {
        if (progress) progress({"Making the channel", 0, 0});
        const auto certificates = wiiCertificates(http, work);
        if (!certificates) return R::fail(certificates.error);
        auto wad = channelWad(input.channel, *input.key, *certificates);
        if (!wad) return R::fail(wad.error);
        files.push_back({"wad/Firecrest.wad", std::move(*wad), {}, false});
    }
    files.push_back(text("README.txt", std::string(kReadme) + (input.key ? kReadmeChannel : "")));

    // ---- the game's own files ----
    std::set<std::string> objects;  // (the .jar has stand-ins for a few of them, the title's panorama: the real ones go)
    for (const auto& [name, file] : content.objects) {
        files.push_back({"falcon/data/assets/" + name, {}, file, false});
        objects.insert("assets/" + name);
    }
    std::error_code ec;
    for (fs::recursive_directory_iterator it(content.root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code itemError;
        if (!it->is_regular_file(itemError)) continue;
        const std::string name = narrow(fs::relative(it->path(), content.root, itemError).generic_wstring());
        if (name != "unpacked.json" && !objects.contains(name)) files.push_back({"falcon/data/" + name, {}, it->path(), false});
    }
    if (ec) return R::fail("disk", "Could not read " + narrow(content.root.wstring()) + ".");
    return R::success(std::move(files));
}

}  // namespace launcher
