#include "game_files.hpp"

#include "animation_reader.hpp"
#include "falcon/assets/zip_archive.hpp"
#include "sha1.hpp"
#include "util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <thread>

namespace launcher {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr int kThreads = 8, kAttempts = 3;

json parseJson(const std::string& text) { return json::parse(text, nullptr, /*allow_exceptions=*/false); }
std::string stringOf(const json& j, const char* key) { return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string(); }

// Tells the window at most ten times a second.
class Throttle {
public:
    explicit Throttle(const ProgressFn& fn) : fn_(fn) {}
    void report(const Progress& p, bool force = false) {
        if (!fn_) return;
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now = std::chrono::steady_clock::now();
        if (!force && now - last_ < std::chrono::milliseconds(100)) return;
        last_ = now;
        fn_(p);
    }

private:
    const ProgressFn& fn_;
    std::mutex mutex_;
    std::chrono::steady_clock::time_point last_{};
};

std::string whyNot(const HttpResponse& r) { return r.error.empty() ? "status " + std::to_string(r.status) : r.error; }

Error downloadError(const std::string& what, const HttpResponse& r, const std::atomic<bool>& cancel) {
    if (cancel.load()) return {"cancelled", "Cancelled."};
    return {r.status == 0 ? "network" : "service", what + " could not be downloaded: " + whyNot(r) + "."};
}

bool writeFile(const fs::path& file, const std::vector<unsigned char>& bytes) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    out.close();
    return static_cast<bool>(out);
}

fs::path folderOf(const char* variable) {
#ifdef _WIN32
    const wchar_t* value = _wgetenv(widen(variable).c_str());
#else
    const char* value = std::getenv(variable);
#endif
    return value != nullptr ? fs::path(value) : fs::path();
}

}  // namespace

const GameVersion& gameVersion() {
    static const GameVersion v = {"26.4.1",
                                  "https://piston-data.mojang.com/v1/objects/c51ee711a01fe08367403248f57ab6be85b372ac/client.jar",
                                  "c51ee711a01fe08367403248f57ab6be85b372ac",
                                  "36",
                                  "https://piston-meta.mojang.com/v1/packages/0ce67b61b37acccf33b9851b92095c2b8343f9a9/36.json",
                                  "0ce67b61b37acccf33b9851b92095c2b8343f9a9"};
    return v;
}

Result<GameInstance> instanceFromJar(const fs::path& jar) {
    using R = Result<GameInstance>;
    if (sha1FileHex(jar) != gameVersion().clientSha1) return R::fail("wrong_jar", "That is not the unchanged client .jar of Minecraft " + gameVersion().id + ".");
    // The launchers keep assets/ some folders above the jar.
    GameInstance found{"the .jar you chose", jar, {}};
    std::error_code ec;
    fs::path up = jar.parent_path();
    for (int i = 0; i < 8 && up.has_relative_path(); ++i, up = up.parent_path()) {
        if (fs::is_directory(up / "assets" / "objects", ec)) {
            found.assets = up / "assets";
            break;
        }
    }
    return R::success(std::move(found));
}

std::optional<GameInstance> findInstance() {
    const std::string id = gameVersion().id;
    const fs::path roaming = folderOf("APPDATA"), user = folderOf("USERPROFILE"), home = folderOf("HOME");
    std::vector<std::pair<std::string, fs::path>> places;
    const auto usual = [&](const char* name, const fs::path& versions) { places.emplace_back(name, versions / id / (id + ".jar")); };
    const auto prism = [&](const char* name, const fs::path& root) { places.emplace_back(name, root / "libraries" / "com" / "mojang" / "minecraft" / id / ("minecraft-" + id + "-client.jar")); };
    if (!roaming.empty()) {
        usual("the Minecraft Launcher", roaming / ".minecraft" / "versions");
        prism("Prism Launcher", roaming / "PrismLauncher");
        places.emplace_back("Pandora Launcher", roaming / "PandoraLauncher" / "libraries" / "net" / "minecraft" / id / ("minecraft-client-" + id + ".jar"));
        usual("Horizon Launcher", roaming / "horizon-launcher" / "minecraft" / "versions");
        std::error_code ec;  // (the Modrinth app names the folder after the loader too: "26.4.1-0.19.2")
        for (fs::directory_iterator it(roaming / "ModrinthApp" / "meta" / "versions", ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = narrow(it->path().filename().wstring());
            if (name == id || name.starts_with(id + "-")) places.emplace_back("the Modrinth App", it->path() / (it->path().filename().wstring() + L".jar"));
        }
    }
    if (!user.empty()) usual("CurseForge", user / "curseforge" / "minecraft" / "Install" / "versions");
    if (!home.empty()) {
        usual("the Minecraft Launcher", home / ".minecraft" / "versions");
        prism("Prism Launcher", home / ".local" / "share" / "PrismLauncher");
    }
    for (const auto& [name, jar] : places) {
        std::error_code ec;
        if (!fs::is_regular_file(jar, ec)) continue;
        auto found = instanceFromJar(jar);
        if (!found) continue;  // (a modded or half-downloaded one)
        found->launcher = name;
        return std::move(*found);
    }
    return std::nullopt;
}

bool GameFiles::isSafeRelativePath(std::string_view path) {
    if (path.empty() || path.size() > 400 || path.front() == '/' || path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos) return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t end = path.find('/', start);
        const std::string_view part = path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
        if (part.empty() || part == "." || part == "..") return false;
        if (end == std::string_view::npos) break;
        start = end + 1;
    }
    return true;
}

Result<std::vector<GameFiles::AssetObject>> GameFiles::parseAssetIndex(const std::string& text) {
    using R = Result<std::vector<AssetObject>>;
    const json j = parseJson(text);
    if (!j.is_object() || !j.contains("objects") || !j["objects"].is_object()) return R::fail("bad_response", "The game's list of sounds was not understood.");
    std::vector<AssetObject> objects;
    for (auto it = j["objects"].begin(); it != j["objects"].end(); ++it) {
        if (it.key().rfind("minecraft/", 0) != 0 || it.key().rfind("minecraft/lang/", 0) == 0 || !isSafeRelativePath(it.key())) continue;
        AssetObject o{it.key(), stringOf(it.value(), "hash"), it.value().is_object() && it.value().contains("size") && it.value()["size"].is_number_unsigned() ? it.value()["size"].get<std::uint64_t>() : 0};
        if (o.hash.size() == 40 && std::all_of(o.hash.begin(), o.hash.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); })) objects.push_back(std::move(o));
    }
    if (objects.empty()) return R::fail("bad_response", "The game's list of sounds is empty.");
    std::sort(objects.begin(), objects.end(), [](const AssetObject& a, const AssetObject& b) { return a.key < b.key; });
    return R::success(std::move(objects));
}

// The jar's assets and data, and the data tables, into work_/<version>. The marker is written last.
Result<bool> GameFiles::unpack(const fs::path& jar, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<bool>;
    const std::vector<unsigned char> tableBytes(tables_.data, tables_.data + tables_.size);
    const fs::path dir = work_ / version_.id, marker = dir / "unpacked.json";
    const std::string wanted = json{{"jar", version_.clientSha1}, {"animations", 1}, {"tables", sha1Hex({reinterpret_cast<const char*>(tableBytes.data()), tableBytes.size()})}}.dump();
    std::string have;
    if (readFile(marker, have) && have == wanted) return R::success(true);
    std::error_code ec;
    fs::remove_all(dir, ec);  // (another version of the tables, or an unpacking that was broken off)
    const auto game = falcon::ZipArchive::open(jar);
    const auto tables = falcon::ZipArchive::fromBytes(tableBytes);
    if (!game || !tables) return R::fail("corrupt", !game ? "The game's .jar could not be opened." : "Firecrest's data tables are missing from this program.");
    Throttle throttle(progress);
    std::vector<std::pair<const falcon::ZipArchive*, std::string>> todo;
    for (std::string& name : game->entryNames()) {
        if ((name.starts_with("assets/") || name.starts_with("data/")) && isSafeRelativePath(name)) todo.emplace_back(&*game, std::move(name));
    }
    for (std::string& name : tables->entryNames()) {
        if (isSafeRelativePath(name)) todo.emplace_back(&*tables, std::move(name));
    }
    for (std::size_t i = 0; i < todo.size(); ++i) {
        if (cancel.load()) return R::fail("cancelled", "Cancelled.");
        throttle.report({"Unpacking the game's files", i, todo.size()});
        const auto bytes = todo[i].first->read(todo[i].second);
        if (!bytes) return R::fail("corrupt", "Could not unpack " + todo[i].second + ".");
        if (!writeFile(dir / fs::path(widen(todo[i].second)), *bytes)) return R::fail("disk", "Cannot write to " + narrow(dir.wstring()) + " (is the disk full?).");
    }
    std::string error;
    const auto animations = falcon::readAnimations(*game, error);  // (the mobs' keyframes, which the game keeps in its code)
    if (!animations) return R::fail("corrupt", "Could not read the mobs' animations (" + error + ").");
    if (!animations->empty() && !writeFileAtomic(dir / "keyframe-animations.txt", *animations)) return R::fail("disk", "Cannot write to " + narrow(dir.wstring()) + ".");
    if (!writeFileAtomic(marker, wanted)) return R::fail("disk", "Cannot write to " + narrow(dir.wstring()) + ".");
    return R::success(true);
}

Result<GameContent> GameFiles::prepare(const GameInstance* instance, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<GameContent>;
    Throttle throttle(progress);
    std::error_code ec;
    fs::create_directories(work_, ec);

    // ---- the client's .jar ----
    const fs::path jar = instance != nullptr ? instance->jar : work_ / "client.jar";
    if (sha1FileHex(jar) != version_.clientSha1) {
        if (instance != nullptr) return R::fail("wrong_jar", "The game's .jar has changed since it was found. Start this program again.");
        const HttpResponse r = http_.download(version_.clientUrl, jar, [&](std::uint64_t done, std::uint64_t total) { throttle.report({"Downloading Minecraft " + version_.id, done, total}); }, &cancel);
        if (!r.ok()) return R::fail(downloadError("Minecraft " + version_.id, r, cancel));
        if (sha1FileHex(jar) != version_.clientSha1) {
            fs::remove(jar, ec);
            return R::fail("corrupt", "The downloaded game did not match its checksum. Try again.");
        }
    }
    if (const auto unpacked = unpack(jar, progress, cancel); !unpacked) return R::fail(unpacked.error);

    // ---- the list of sounds: the launcher's own copy (it is revised now and then; every file in it is named by its hash), or the vendor's ----
    std::string indexText;
    const fs::path assets = instance != nullptr ? instance->assets : fs::path();
    if (assets.empty() || !readFile(assets / "indexes" / (version_.indexId + ".json"), indexText) || !parseAssetIndex(indexText)) {
        const fs::path kept = work_ / "index.json";
        if (!readFile(kept, indexText) || sha1Hex(indexText) != version_.indexSha1) {
            const HttpResponse r = http_.get(version_.indexUrl);
            if (!r.ok()) return R::fail(downloadError("The list of sounds", r, cancel));
            if (sha1Hex(r.body) != version_.indexSha1) return R::fail("corrupt", "The downloaded list of sounds did not match its checksum. Try again.");
            indexText = r.body;
            writeFileAtomic(kept, indexText);
        }
    }
    const auto objects = parseAssetIndex(indexText);
    if (!objects) return R::fail(objects.error);

    // ---- the sounds: from the launcher's folder when they are whole there, else downloaded ----
    GameContent content;
    content.root = work_ / version_.id;
    content.objects.resize(objects->size());
    std::atomic<std::size_t> next{0}, finished{0};
    std::mutex errorMutex;
    Error problem;
    const auto work = [&] {
        for (std::size_t i; (i = next.fetch_add(1)) < objects->size() && !cancel.load();) {
            const AssetObject& o = (*objects)[i];
            const fs::path place = fs::path(o.hash.substr(0, 2)) / o.hash, own = work_ / "objects" / place;
            content.objects[i].first = o.key;
            if (!assets.empty() && sha1FileHex(assets / "objects" / place) == o.hash) {
                content.objects[i].second = assets / "objects" / place;
            } else {
                content.objects[i].second = own;
                HttpResponse r;
                bool whole = sha1FileHex(own) == o.hash;
                for (int attempt = 0; !whole && attempt < kAttempts && !cancel.load(); ++attempt) {
                    if (attempt > 0) std::this_thread::sleep_for(std::chrono::milliseconds(400 * attempt));
                    r = http_.download("https://resources.download.minecraft.net/" + o.hash.substr(0, 2) + "/" + o.hash, own, nullptr, &cancel);
                    whole = r.ok() && sha1FileHex(own) == o.hash;
                }
                if (!whole) {
                    std::error_code removed;
                    fs::remove(own, removed);
                    std::lock_guard<std::mutex> lock(errorMutex);
                    if (problem.code.empty()) problem = r.ok() ? Error{"corrupt", "A sound (" + o.key + ") did not match its checksum. Try again."} : downloadError("The game's sounds", r, cancel);
                    next = objects->size();  // (the others stop too)
                    return;
                }
            }
            throttle.report({"Checking the game's sounds", ++finished, objects->size()});
        }
    };
    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) threads.emplace_back(work);
    for (std::thread& t : threads) t.join();
    if (cancel.load()) return R::fail("cancelled", "Cancelled.");
    if (!problem.code.empty()) return R::fail(problem);
    return R::success(std::move(content));
}

}  // namespace launcher
