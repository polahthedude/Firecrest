#include "packs.hpp"

#include "sha1.hpp"
#include "util.hpp"

#include "falcon/assets/data_packs.hpp"
#include "falcon/assets/zip_archive.hpp"

#include <algorithm>
#include <cctype>

namespace launcher {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr const char* kApi = "https://api.modrinth.com/v2/";
constexpr const char* kFiles = "https://cdn.modrinth.com/";
constexpr std::uint64_t kLargest = 64ull << 20;  // (what the Wii's game takes: docs/horizon-parity-gaps.md)

std::string text(const json& j, const char* key) { return j.is_object() && j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : std::string(); }

Result<json> ask(HttpClient& http, const std::string& url) {
    using R = Result<json>;
    const HttpResponse r = http.get(url);
    if (r.status == 0) return R::fail("network", "Modrinth could not be reached: " + r.error + ".");
    if (r.status == 429) return R::fail("busy", "Modrinth asks to wait. Try again in a minute.");
    json answer = json::parse(r.body, nullptr, false);
    if (!r.ok() || answer.is_discarded()) return R::fail("service", "Modrinth did not give an answer that can be used (" + std::to_string(r.status) + "). Try again later.");
    return R::success(std::move(answer));
}

// A name that a FAT card, the console and the options file ('|' between the packs) can all hold.
std::string cardName(std::string name) {
    for (char& c : name) {
        if (std::isalnum(static_cast<unsigned char>(c)) == 0 && std::string_view(" ._-+()").find(c) == std::string_view::npos) c = '_';
    }
    if (lowerCase(name).ends_with(".zip")) name.resize(name.size() - 4);
    if (name.size() > 80) name.resize(80);
    while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
    name.erase(0, std::min(name.size(), name.find_first_not_of(" .")));
    return name.empty() ? "pack" : name;
}

bool isWorldName(const std::string& world) { return !world.empty() && world.find('/') == std::string::npos && GameFiles::isSafeRelativePath(world); }

// The game's folder on a Wii's card, or on a New 3DS's.
std::string gameFolder(const fs::path& card) {
    std::error_code ec;
    return !fs::exists(card / "falcon", ec) && fs::exists(card / "3ds" / "falcon", ec) ? "3ds/falcon/game" : "falcon/game";
}

std::string placeOf(const fs::path& card, PackKind kind, const std::string& world) {
    return gameFolder(card) + (kind == PackKind::Resource ? "/resourcepacks" : world.empty() ? "/datapacks" : "/saves/" + world + "/datapacks");
}

// The file that is taken: the newest release for the game's version (they come newest first), else the newest of any kind; of its files the main one.
struct PackFile {
    std::string url, sha1, name, version;  // name: what it is called on the card
    std::uint64_t size = 0;
    bool needsMore = false;
};
Result<PackFile> newestFile(HttpClient& http, PackKind kind, const std::string& id) {
    using R = Result<PackFile>;
    const auto versions = ask(http, std::string(kApi) + "project/" + urlEncode(id) + "/version?" +
                                        formEncode({{"loaders", json::array({kind == PackKind::Resource ? "minecraft" : "datapack"}).dump()}, {"game_versions", json::array({gameVersion().id}).dump()}, {"include_changelog", "false"}}));
    if (!versions) return R::fail(versions.error);
    const json *version = nullptr, *file = nullptr;
    for (const json& v : *versions) {
        if (v.is_object() && v.contains("files") && v["files"].is_array() && (version == nullptr || (text(*version, "version_type") != "release" && text(v, "version_type") == "release"))) version = &v;
    }
    if (version != nullptr) {
        for (const json& f : (*version)["files"]) {
            if (lowerCase(text(f, "filename")).ends_with(".zip") && (file == nullptr || (f.contains("primary") && f["primary"] == true))) file = &f;
        }
    }
    if (file == nullptr) return R::fail("none", "It has no .zip for Minecraft " + gameVersion().id + ".");
    const std::string url = text(*file, "url"), sha1 = file->contains("hashes") ? text((*file)["hashes"], "sha1") : "";
    if (!url.starts_with(kFiles) || sha1.size() != 40) return R::fail("service", "Modrinth did not say where the file is.");
    const std::uint64_t size = file->contains("size") && (*file)["size"].is_number_unsigned() ? (*file)["size"].get<std::uint64_t>() : 0;
    if (size > kLargest) return R::fail("size", "It is " + std::to_string(size >> 20) + " MB, and the console can take packs of up to 64 MB.");
    PackFile found{url, sha1, cardName(text(*file, "filename")) + ".zip", text(*version, "version_number"), size, false};
    if (version->contains("dependencies") && (*version)["dependencies"].is_array()) {
        for (const json& d : (*version)["dependencies"]) found.needsMore |= text(d, "dependency_type") == "required";
    }
    return R::success(std::move(found));
}

std::int64_t number(const json& j, const char* key) { return j.is_object() && j.contains(key) && j[key].is_number_integer() ? j[key].get<std::int64_t>() : 0; }

}  // namespace

Result<json> searchPacks(HttpClient& http, PackKind kind, const std::string& query, int offset) {
    json facets = json::array({json::array({kind == PackKind::Resource ? "project_type:resourcepack" : "project_type:datapack"}), json::array({"versions:" + gameVersion().id})});
    if (kind == PackKind::Resource) facets.push_back(json::array({"categories:8x-", "categories:16x"}));
    const auto answer = ask(http, std::string(kApi) + "search?" + formEncode({{"query", query}, {"facets", facets.dump()}, {"index", query.empty() ? "downloads" : "relevance"}, {"limit", "20"}, {"offset", std::to_string(offset)}}));
    if (!answer) return answer;
    json found = {{"total", 0}, {"items", json::array()}};
    if (answer->is_object() && answer->contains("total_hits") && (*answer)["total_hits"].is_number_integer()) found["total"] = (*answer)["total_hits"];
    for (const json& hit : answer->is_object() ? answer->value("hits", json::array()) : json::array()) {
        const std::string id = text(hit, "project_id"), icon = text(hit, "icon_url");
        if (id.empty()) continue;
        found["items"].push_back({{"id", id}, {"title", text(hit, "title")}, {"author", text(hit, "author")}, {"about", text(hit, "description")},
                                  {"downloads", number(hit, "downloads")}, {"icon", icon.starts_with(kFiles) ? icon : ""}});
    }
    return Result<json>::success(std::move(found));
}

Result<json> packPage(HttpClient& http, PackKind kind, const std::string& id) {
    const auto about = ask(http, std::string(kApi) + "project/" + urlEncode(id));
    if (!about) return about;
    const json license = about->is_object() && about->contains("license") ? (*about)["license"] : json();
    const std::string icon = text(*about, "icon_url"), name = text(license, "name");
    json page = {{"id", id}, {"title", text(*about, "title")}, {"about", text(*about, "description")}, {"icon", icon.starts_with(kFiles) ? icon : ""}, {"downloads", number(*about, "downloads")},
                 {"followers", number(*about, "followers")}, {"updated", text(*about, "updated")}, {"license", name.empty() ? text(license, "id") : name},
                 {"web", std::string("https://modrinth.com/") + (kind == PackKind::Resource ? "resourcepack/" : "datapack/") + urlEncode(text(*about, "slug"))},
                 {"body", text(*about, "body").substr(0, 200000)}, {"gallery", json::array()}, {"problem", ""}};
    for (const json& picture : about->is_object() ? about->value("gallery", json::array()) : json::array()) {
        const std::string small = text(picture, "url"), large = text(picture, "raw_url");
        if (small.starts_with(kFiles)) page["gallery"].push_back({{"small", small}, {"large", large.starts_with(kFiles) ? large : small}, {"title", text(picture, "title")}});
    }
    const auto file = newestFile(http, kind, id);
    if (file) page["name"] = file->name, page["version"] = file->version, page["size"] = file->size, page["needsMore"] = file->needsMore;
    else page["name"] = "", page["problem"] = file.error.message;
    return Result<json>::success(std::move(page));
}

Result<FetchedPack> packFromFile(PackKind kind, const fs::path& zip, const std::string& name, const fs::path& card, const std::string& world) {
    using R = Result<FetchedPack>;
    if (kind == PackKind::Data && !world.empty() && !isWorldName(world)) return R::fail("world", "That world is not on the card.");
    std::error_code ec;
    if (const std::uintmax_t size = fs::file_size(zip, ec); !ec && size > kLargest) return R::fail("size", "It is " + std::to_string(size >> 20) + " MB, and the console can take packs of up to 64 MB.");
    const auto content = falcon::ZipArchive::open(zip);
    if (!content) return R::fail("unknown", "The file is not a .zip that can be read.");
    if (!content->contains("pack.mcmeta")) return R::fail("unknown", "The file is not a pack that the game can read: it has no pack.mcmeta at its top. If the pack is a folder inside it, make a .zip of what is in that folder.");
    // A folder at the pack's top, or at an overlay's ("26_4/data/..."); `kind`: one in it, after the namespace ("data/x/worldgen/...").
    const auto has = [&](const std::string& top, const std::string& kind = {}) {
        return content->anyEntry([&](const std::string& entry) {
            const std::size_t at = entry.starts_with(top) ? 0 : entry.find('/') + 1;
            if (entry.compare(at, top.size(), top) != 0) return false;
            const std::size_t space = kind.empty() ? 0 : entry.find('/', at + top.size());
            return kind.empty() || (space != std::string::npos && entry.compare(space + 1, kind.size(), kind) == 0);
        });
    };
    const bool data = has("data/"), pictures = has("assets/");
    if (kind == PackKind::Resource && data && !pictures) return R::fail("kind", "This is a data pack. Add it under Data packs.");
    if (kind == PackKind::Data && pictures && !data) return R::fail("kind", "This is a resource pack. Add it under Resource packs.");
    FetchedPack pack;
    pack.name = cardName(name) + ".zip";
    pack.files.push_back({placeOf(card, kind, world) + "/" + pack.name, {}, zip, false});
    if (kind == PackKind::Resource) return R::success(std::move(pack));
    const auto say = [&](const std::string& what) { pack.note += (pack.note.empty() ? "" : " ") + what; };
    if (const std::string problem = falcon::datapacks::inspect(zip).problem; !problem.empty()) say("It may not work: " + problem + ".");
    if (const std::string parts = falcon::datapacks::unread(zip); !parts.empty()) say("Firecrest does not use these parts of it: " + parts + ".");
    if (!world.empty() && (has("data/", "worldgen/") || has("data/", "dimension/"))) say("It changes how land is made, so in " + world + " the ground may no longer meet what was built.");
    if (pictures) {  // (one file that is both, as the mob variants' packs are)
        pack.files.push_back({placeOf(card, PackKind::Resource, "") + "/" + pack.name, {}, zip, false});
        say("Its pictures went along: turn it on under Resource Packs too.");
    }
    return R::success(std::move(pack));
}

Result<FetchedPack> fetchPack(HttpClient& http, PackKind kind, const std::string& id, const fs::path& card, const std::string& world, const fs::path& work, const ProgressFn& progress, const std::atomic<bool>& cancel) {
    using R = Result<FetchedPack>;
    const auto file = newestFile(http, kind, id);
    if (!file) return R::fail(file.error);
    const fs::path zip = work / (file->sha1 + ".zip");
    if (sha1FileHex(zip) != file->sha1) {
        const HttpResponse r = http.download(file->url, zip, [&](std::uint64_t done, std::uint64_t total) { if (progress) progress({"Downloading", done, total}); }, &cancel);
        if (cancel.load()) return R::fail("cancelled", "Cancelled.");
        if (!r.ok()) return R::fail("network", "The download did not work: " + (r.error.empty() ? "answer " + std::to_string(r.status) : r.error) + ".");
        if (sha1FileHex(zip) != file->sha1) {
            std::error_code ec;
            fs::remove(zip, ec);
            return R::fail("corrupt", "The download arrived damaged. Try again.");
        }
    }
    auto pack = packFromFile(kind, zip, file->name, card, world);
    if (pack) pack->needsMore = file->needsMore;
    return pack;
}

std::vector<std::string> worldsOnCard(const fs::path& card) {
    std::vector<std::string> worlds;
    std::error_code ec, none;
    if (card.empty()) return worlds;
    for (fs::directory_iterator it(card / gameFolder(card) / "saves", ec), end; !ec && it != end; it.increment(ec)) {
        if (fs::exists(it->path() / "level.dat", none)) worlds.push_back(narrow(it->path().filename().wstring()));
    }
    std::sort(worlds.begin(), worlds.end());
    return worlds;
}

std::vector<std::string> packsOnCard(const fs::path& card, PackKind kind, const std::string& world) {
    std::vector<std::string> packs;
    std::error_code ec, none;
    if (card.empty() || (kind == PackKind::Data && !world.empty() && !isWorldName(world))) return packs;
    for (fs::directory_iterator it(card / fs::path(widen(placeOf(card, kind, world))), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = narrow(it->path().filename().wstring());
        if (fs::exists(it->path() / "pack.mcmeta", none) || lowerCase(name).ends_with(".zip")) packs.push_back(name);
    }
    std::sort(packs.begin(), packs.end());
    return packs;
}

bool removePack(const fs::path& card, PackKind kind, const std::string& world, const std::string& name) {
    const auto packs = packsOnCard(card, kind, world);
    if (std::find(packs.begin(), packs.end(), name) == packs.end()) return false;
    std::error_code ec;
    fs::remove_all(card / fs::path(widen(placeOf(card, kind, world))) / fs::path(widen(name)), ec);
    return !ec;
}

}  // namespace launcher
