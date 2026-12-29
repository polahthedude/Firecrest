#include "game_data.hpp"

#include "legacy4j.hpp"
#include "pack_pictures.hpp"
#include "util.hpp"

#include "icon_baker.hpp"

#include "falcon/assets/file_bundle.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/collision_shapes.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/recipes.hpp"

#include <algorithm>
#include <set>

namespace launcher {

namespace fs = std::filesystem;

Result<std::vector<PackageFile>> gameDataFiles(const MenuLook& look, const GameContent& content, const fs::path& work, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<std::vector<PackageFile>>;
    std::vector<PackageFile> files;
    // ---- made here once, because a console would take minutes over it ----
    if (progress) progress({"Drawing the item icons", 0, 0});
    const fs::path cache = work / "cache";
    const falcon::BakedIcons icons = falcon::bakeIcons(content.root, cache, look.pictures);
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

    for (PackageFile& f : menuSoundFiles(look.sounds)) files.push_back(std::move(f));

    // ---- the game's own files ----
    if (progress) progress({"Putting the small files together", 0, 0});
    std::vector<std::pair<std::string, fs::path>> own;
    std::set<std::string> objects;  // (the .jar has stand-ins for a few of them, the title's panorama: the real ones go)
    for (const auto& [name, file] : content.objects) {
        own.emplace_back("assets/" + name, file);
        objects.insert("assets/" + name);
    }
    std::error_code ec;
    for (fs::recursive_directory_iterator it(content.root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code itemError;
        if (!it->is_regular_file(itemError)) continue;
        const std::string name = narrow(fs::relative(it->path(), content.root, itemError).generic_wstring());
        if (name != "unpacked.json" && !objects.contains(name)) own.emplace_back(name, it->path());
    }
    if (ec) return R::fail("disk", "Could not read " + narrow(content.root.wstring()) + ".");
    // Its 22,000 small files go as one: a console's card took most of a minute to find and open those a world needs, and a PC minutes to write them.
    falcon::bundle::Made small = falcon::bundle::makeOf(own);
    if (small.bytes.empty()) return R::fail("prepare", "The game's files could not be put together (" + small.error + ").");
    const std::set<std::string> in(small.names.begin(), small.names.end());
    for (const auto& [name, file] : own) {
        if (!in.contains(name)) files.push_back({"falcon/data/" + name, {}, file, false});
    }
    files.push_back({"falcon/data/files.fcb", std::move(small.bytes), {}, false});
    for (const std::string& name : small.names) files.push_back({"falcon/data/" + name, {}, {}, false, true});  // (what a build before 0.32.0 put there)
    PackPictures builtIn(content.root, work);
    for (const char* name : {"programmer_art", "high_contrast"}) {
        // (one of the launcher's objects, named by its hash there; the icons' file goes by the .zip's own name)
        const std::string file = std::string(name) + ".zip";
        const auto object = std::find_if(content.objects.begin(), content.objects.end(), [&](const auto& o) { return o.first == "minecraft/resourcepacks/" + file; });
        const fs::path zip = work / "cache" / "pack_icons" / file;
        fs::create_directories(zip.parent_path(), ec);
        if (object != content.objects.end()) fs::copy_file(object->second, zip, fs::copy_options::overwrite_existing, ec);
        auto pictures = builtIn.of(zip, "falcon/data/pack_icons", progress, cancel);
        if (cancel.load()) return R::fail("cancelled", "Cancelled.");
        if (pictures) files.push_back(std::move(*pictures));
        else logLine(std::string(name) + ": no item icons: " + pictures.error.message);
    }
    return R::success(std::move(files));
}

}  // namespace launcher
