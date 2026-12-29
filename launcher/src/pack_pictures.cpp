#include "pack_pictures.hpp"

#include "packs.hpp"
#include "util.hpp"

#include "icon_baker.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/assets/zip_archive.hpp"
#include "falcon/render/icon_cache.hpp"

#include <future>

namespace launcher {

namespace fs = std::filesystem;

PackPictures::PackPictures(fs::path root, fs::path work) : root_(std::move(root)), work_(std::move(work)) {}
PackPictures::~PackPictures() = default;

Result<PackageFile> PackPictures::of(const fs::path& zip, const std::string& folder, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<PackageFile>;
    auto content = falcon::ZipArchive::open(zip);
    if (!content) return R::fail("unknown", "not a .zip that can be read");
    const std::string name = falcon::packIconFile(content->stamp());
    const fs::path kept = work_ / "cache" / "pack_icons" / name;
    PackageFile file{folder + "/" + name, {}, kept, false};
    if (falcon::IconFile::open(kept)) return R::success(std::move(file));
    const auto png = content->read("pack.png");
    const auto picture = png ? falcon::decodePng(*png) : std::nullopt;
    if (!baker_) baker_ = std::make_unique<falcon::PackIconBaker>(root_, work_ / "cache");
    std::atomic<int> done{0}, total{0};
    const std::string label = "Drawing the item icons of " + narrow(zip.stem().wstring());
    auto drawing = std::async(std::launch::async, [&] { return baker_->bake(falcon::makeZipPack(std::move(*content)), picture, done, total, cancel); });
    while (drawing.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready) {
        if (progress) progress({label, static_cast<std::uint64_t>(done.load()), static_cast<std::uint64_t>(total.load())});
    }
    const falcon::BakedIcons baked = drawing.get();
    if (cancel.load()) return R::fail("cancelled", "Cancelled.");
    if (baked.file.empty()) return R::fail("prepare", baked.error);
    std::error_code ec;
    fs::create_directories(kept.parent_path(), ec);
    if (!writeFileAtomic(kept, std::string(baked.file.begin(), baked.file.end()))) return R::fail("disk", "Cannot write to " + narrow(kept.parent_path().wstring()) + ".");
    return R::success(std::move(file));
}

std::vector<PackageFile> PackPictures::ofCard(const fs::path& card, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    std::vector<PackageFile> files;
    const std::string game = gameFolder(card);
    for (const std::string& name : packsOnCard(card, PackKind::Resource, "")) {
        const fs::path zip = card / fs::path(widen(game + "/resourcepacks/" + name));
        const std::string to = packPictureFile(card, zip);
        std::error_code ec;
        if (cancel.load() || to.empty() || fs::exists(card / fs::path(widen(to)), ec)) continue;
        auto file = of(zip, game + "/falcon_cache/icons", progress, cancel);
        if (file) files.push_back(std::move(*file));
        else logLine(name + ": no item icons: " + file.error.message);
    }
    return files;
}

std::string packPictureFile(const fs::path& card, const fs::path& zip) {
    std::error_code ec;
    if (!fs::is_regular_file(zip, ec)) return {};
    const auto content = falcon::ZipArchive::open(zip);
    return content ? gameFolder(card) + "/falcon_cache/icons/" + falcon::packIconFile(content->stamp()) : std::string();
}

}  // namespace launcher
