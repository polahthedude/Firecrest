#include "falcon/packs/pack_store.hpp"

#include "falcon/assets/zip_archive.hpp"
#include "falcon/platform/download.hpp"
#include "falcon/platform/http.hpp"
#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <system_error>
#include <thread>

namespace falcon::packstore {
namespace {

namespace fs = std::filesystem;
using nlohmann::json;

constexpr const char* kVersions[] = {"26.4.1", "26.4"};  // what a pack may say it is for (this version's first)

std::string encoded(const std::string& s) {
    std::string out;
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (u < 128 && (std::isalnum(u) != 0 || c == '-' || c == '_' || c == '.' || c == '~')) out += c;
        else out += '%', out += "0123456789ABCDEF"[u >> 4], out += "0123456789ABCDEF"[u & 15];
    }
    return out;
}

// The answer without what is not shown: a pack's every version, picture and file made it several times as large in memory.
json parsed(const std::string& text) {
    static constexpr const char* kLeftOut[] = {"versions", "gallery", "changelog", "categories", "display_categories", "dependencies"};
    return json::parse(text, [](int, json::parse_event_t event, json& value) {
        return event != json::parse_event_t::key || !value.is_string() || std::none_of(std::begin(kLeftOut), std::end(kLeftOut), [&](const char* k) { return value.get_ref<const std::string&>() == k; });
    }, false);
}

// (what comes from outside may hold anything: only the kind that is expected is taken)
std::string word(const json& of, const char* key) {
    const auto it = of.is_object() ? of.find(key) : of.end();
    if (!of.is_object() || it == of.end() || !it->is_string()) return {};
    std::string s = it->get<std::string>();
    for (char& c : s)
        if (static_cast<unsigned char>(c) < ' ') c = ' ';
    return s;
}
std::uint64_t number(const json& of, const char* key) {
    if (!of.is_object()) return 0;
    const auto it = of.find(key);
    if (it == of.end() || !it->is_number()) return 0;
    const double v = it->get<double>();
    return v > 0 && v < 1e15 ? static_cast<std::uint64_t>(v) : 0;
}
const json& listIn(const json& of, const char* key) {
    static const json none = json::array();
    if (!of.is_object()) return none;
    const auto it = of.find(key);
    return it != of.end() && it->is_array() ? *it : none;
}

std::string answerProblem(const HttpAnswer& a) {
    if (a.status == 200) return {};
    if (a.status == 0) return "No answer from Modrinth: " + (a.error.empty() ? "is the console online?" : a.error);
    if (a.status == 429) return "Modrinth is asked too often. Wait a minute, then try again";
    return "Modrinth answered with an error (" + std::to_string(a.status) + ")";
}

HttpAnswer ask(const std::string& path) { return httpsRequest("GET", "api.modrinth.com", path); }

}  // namespace

std::string searchPath(Kind kind, const std::string& words, Order order, int from) {
    std::string versions;
    for (const char* v : kVersions) versions += std::string(versions.empty() ? "" : ",") + "\"versions:" + v + "\"";
    const std::string facets = std::string("[[\"project_type:") + (kind == Kind::Resource ? "resourcepack" : "datapack") + "\"],[" + versions + "]]";
    return "/v2/search?limit=" + std::to_string(kPageSize) + "&offset=" + std::to_string(from) + "&index=" + (order == Order::Best ? "relevance" : order == Order::Downloads ? "downloads" : "updated") +
           "&facets=" + encoded(facets) + (words.empty() ? "" : "&query=" + encoded(words));
}

std::string filesPath(Kind kind, const std::string& id, const std::string& gameVersion) {
    if (id.empty() || id.size() > 64 || !std::all_of(id.begin(), id.end(), [](unsigned char c) { return c < 128 && (std::isalnum(c) != 0 || c == '-' || c == '_'); })) return {};
    return "/v2/project/" + id + "/version?include_changelog=false&loaders=" + encoded(kind == Kind::Resource ? "[\"minecraft\"]" : "[\"datapack\"]") + "&game_versions=" + encoded("[\"" + gameVersion + "\"]");
}

Page readPage(const std::string& text) {
    Page out;
    const json doc = parsed(text);
    if (!doc.is_object() || !doc.contains("hits")) return out.error = "The answer cannot be read", out;
    out.total = static_cast<int>(std::min<std::uint64_t>(number(doc, "total_hits"), 10000));
    for (const json& e : listIn(doc, "hits")) {
        Listing l;
        l.id = word(e, "project_id"), l.title = word(e, "title"), l.about = word(e, "description"), l.author = word(e, "author"), l.downloads = number(e, "downloads");
        if (const std::uint64_t c = number(e, "color"); c != 0) l.color = static_cast<std::uint32_t>(c & 0xFFFFFF);
        if (!l.id.empty() && !l.title.empty()) out.items.push_back(std::move(l));
    }
    return out;
}

File readFile(const std::string& text) {
    File out;
    const json list = parsed(text);
    if (!list.is_array()) return out.error = "The answer cannot be read", out;
    if (list.empty()) return out.error = "It has no file for this version of the game", out;
    const json* file = nullptr;
    for (const json& f : listIn(list[0], "files"))
        if (file == nullptr || (f.is_object() && f.contains("primary") && f["primary"] == true)) file = &f;
    if (file == nullptr) return out.error = "It has no file for this version of the game", out;
    out.version = word(list[0], "version_number"), out.name = word(*file, "filename"), out.url = word(*file, "url"), out.size = number(*file, "size");
    if (file->is_object() && file->contains("hashes")) out.sha1 = word((*file)["hashes"], "sha1");
    for (char& c : out.sha1) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (out.sha1.size() != 40 || !ownServer(out.url)) out.error = "The site gives no safe address for its file";
    else if (std::string end = out.name.size() > 4 ? out.name.substr(out.name.size() - 4) : ""; end != ".zip" && end != ".ZIP") out.error = "Its file is not a .zip";
    return out;
}

std::string safeFileName(const std::string& name) {
    std::string out;
    for (const char c : name) {
        const auto u = static_cast<unsigned char>(c);
        const bool good = u < 128 && (std::isalnum(u) != 0 || std::string_view(" ._-+()[]").find(c) != std::string_view::npos);
        if (good || (!out.empty() && out.back() != '_')) out += good ? c : '_';
    }
    if (out.size() >= 4 && (out.ends_with(".zip") || out.ends_with(".ZIP"))) out.resize(out.size() - 4);
    if (out.size() > 60) out.resize(60);
    while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
    out.erase(0, out.find_first_not_of("._ "));
    return (out.empty() ? "pack" : out) + ".zip";
}

bool ownServer(const std::string& url) {
    WebUrl to;
    return parseWebUrl(url, to) && to.secure && to.port == 443 && to.host == "cdn.modrinth.com";
}

Page search(Kind kind, const std::string& words, Order order, int from) {
    const HttpAnswer a = ask(searchPath(kind, words, order, from));
    Page out;
    if (out.error = answerProblem(a); out.error.empty()) out = readPage(a.body);
    if (!out.error.empty()) log::line("pack browser: %s\n", out.error.c_str());
    return out;
}

File newestFile(Kind kind, const std::string& id) {
    File out;
    for (const char* version : kVersions) {
        const std::string path = filesPath(kind, id, version);
        if (path.empty()) return out.error = "The answer cannot be read", out;
        const HttpAnswer a = ask(path);
        out = File();
        if (out.error = answerProblem(a); !out.error.empty()) break;
        out = readFile(a.body);
        if (out.error.empty() || !out.name.empty()) break;  // (there is one, good or not)
    }
    if (!out.error.empty()) log::line("pack browser: %s: %s\n", id.c_str(), out.error.c_str());
    return out;
}

Installed install(const File& file, const fs::path& folder, std::atomic<std::uint64_t>& done, const std::atomic<bool>& cancel) {
    Installed out;
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path to = folder / safeFileName(file.name), part = folder / (safeFileName(file.name) + ".part");
    if (fs::exists(to, ec) && sha1OfFile(to) == file.sha1) return out.file = to, out;  // (here already)
    constexpr std::uint64_t most = 250ull << 20;  // (as a server's pack)
    if (!downloadToFile(file.url, part, most, done, cancel, out.error)) {
        log::line("pack browser: %s: %s\n", file.name.c_str(), out.error.c_str());
        return out.error = "The download did not work: " + out.error, out;
    }
    if (sha1OfFile(part) != file.sha1) out.error = "The download is damaged: try again";
    else if (const auto zip = ZipArchive::open(part); !zip || !zip->contains("pack.mcmeta")) out.error = "It is not a pack the game can open";
    if (out.error.empty()) {
        fs::remove(to, ec);  // (an older one of the same name)
        ec.clear();
        fs::rename(part, to, ec);
        if (ec) out.error = "The pack could not be saved: " + ec.message();
    }
    if (!out.error.empty()) {
        fs::remove(part, ec);
        log::line("pack browser: %s: %s\n", file.name.c_str(), out.error.c_str());
        return out;
    }
    log::line("pack browser: %s is here, %.1f MB\n", to.filename().string().c_str(), static_cast<double>(done.load()) / 1048576.0);
    return out.file = to, out;
}

void onThread(std::function<void()> work, std::function<void(const char*)> failed) {
    try {
        std::thread([work = std::move(work), failed] {
            try {
                work();
            } catch (const std::bad_alloc&) {
                failed("There is not enough memory for it now");
            } catch (const std::exception& e) {
                failed(e.what());
            }
        }).detach();
    } catch (const std::system_error&) {
        failed("There is not enough memory for it now");
    }
}

}  // namespace falcon::packstore
