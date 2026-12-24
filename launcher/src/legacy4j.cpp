#include "legacy4j.hpp"

#include "util.hpp"

#include "falcon/assets/zip_archive.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstring>
#include <iterator>

namespace launcher {

namespace {

// (the names in the mod are the game's own in lower case: icon/food_small.png is "lce:icon_food")
constexpr const char* kPictures[] = {"structures", "decoration", "Redstone_and_Transport", "Materials", "food", "tools", "brewing", "misc", "armour", "mechanisms", "transport"};
constexpr int kSize = 32;
constexpr std::size_t kLongest = 128 * 1024;  // (a menu sound is 4 to 8 KB)

struct Sound {
    const char *event, *file, *older;
};
constexpr Sound kSounds[] = {{"falcon:ui.focus", "assets/legacy/sounds/focus.ogg", nullptr},
                             {"falcon:ui.back", "assets/legacy/sounds/back.ogg", nullptr},
                             {"falcon:ui.fail", "assets/legacy/sounds/craft_fail.ogg", nullptr},
                             {"falcon:ui.press", "resourcepacks/legacy_resources/assets/minecraft/sounds/ui/press.ogg", "assets/minecraft/sounds/ui/press.ogg"}};  // (its older place: 1.8.0 and before)

}  // namespace

Result<Legacy4J> readLegacy4J(const std::filesystem::path& jar) {
    using R = Result<Legacy4J>;
    const auto zip = falcon::ZipArchive::open(jar);
    if (!zip) return R::fail("unknown", "That is not a .jar that can be read.");
    Legacy4J found;
    for (const char* name : kPictures) {
        const std::string icon = "assets/legacy/textures/gui/sprites/icon/" + lowerCase(name);
        auto png = zip->read(icon + "_small.png");
        if (!png) png = zip->read(icon + ".png");  // (the mod's 1.7)
        auto image = png ? falcon::decodePng(*png) : std::nullopt;
        if (!image || image->width != kSize || image->height != kSize) return R::fail("no_art", "The menu pictures were not found in it. Choose the .jar of the Legacy4J mod, version 1.8 or newer.");
        found.pictures.emplace(std::string("lce:icon_") + name, std::move(*image));
    }
    for (const Sound& s : kSounds) {
        auto ogg = zip->read(s.file);
        if (!ogg && s.older != nullptr) ogg = zip->read(s.older);
        if (ogg && ogg->size() > 4 && ogg->size() <= kLongest && std::memcmp(ogg->data(), "OggS", 4) == 0) found.sounds.emplace(s.event, std::move(*ogg));
    }
    return R::success(std::move(found));
}

std::vector<PackageFile> menuSoundFiles(const std::map<std::string, std::vector<unsigned char>>& sounds) {
    std::vector<PackageFile> files;
    nlohmann::json list = nlohmann::json::object();
    for (const auto& [event, ogg] : sounds) {
        const std::string name = "falcon_ui/" + event.substr(event.rfind('.') + 1);
        list[event] = {{"sounds", {name}}};
        files.push_back({"falcon/data/assets/minecraft/sounds/" + name + ".ogg", ogg, {}, false});
    }
    const std::string text = list.dump();
    files.push_back({"falcon/data/assets/falcon/sounds.json", std::vector<unsigned char>(text.begin(), text.end()), {}, false});
    return files;
}

}  // namespace launcher
