#include "falcon/assets/data_packs.hpp"
#include "falcon/assets/file_bundle.hpp"

#include "falcon/assets/resource_source.hpp"
#include "falcon/assets/zip_archive.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <functional>
#include <map>
#include <mutex>
#include <regex>
#include <set>

namespace falcon::datapacks {
namespace {
namespace fs = std::filesystem;
using nlohmann::json;

// The names of a pack's files with a number each: sorted, in pages of 2 KB, each name as what it has more than the one before it (a hash map of
// Terralith's 2,900 took 300 KB, this takes 40).
class FileNames {
public:
    FileNames() = default;
    explicit FileNames(const std::map<std::string, std::uint8_t>& names) : count_(names.size()) {
        std::string before, page;
        const auto finish = [&] {
            if (!page.empty()) pages_.emplace_back(page.begin(), page.end());
            page.clear();
        };
        for (const auto& [name, number] : names) {
            if (page.size() + name.size() > 2048) finish();
            std::size_t same = 0;
            while (!page.empty() && same < 255 && same < name.size() && same < before.size() && name[same] == before[same]) ++same;
            const std::size_t rest = name.size() - same;
            for (const std::size_t b : {same, rest & 255, rest >> 8 & 255, std::size_t{number}}) page += static_cast<char>(b);
            page.append(name, same);
            before = name;
        }
        finish();
    }
    [[nodiscard]] std::size_t size() const { return count_; }
    void each(const std::function<void(const std::string& name, std::uint8_t number)>& visit) const {
        for (const Page& page : pages_) walk(page, [&](const std::string& name, std::uint8_t number) { return visit(name, number), true; });
    }
    [[nodiscard]] std::optional<std::uint8_t> find(std::string_view name) const {
        auto page = std::upper_bound(pages_.begin(), pages_.end(), name, [](std::string_view n, const Page& p) { return n < first(p); });
        std::optional<std::uint8_t> found;
        if (page != pages_.begin()) walk(*--page, [&](const std::string& at, std::uint8_t number) {
            if (at == name) found = number;
            return at < name;
        });
        return found;
    }

private:
    using Page = std::vector<char>;
    static std::size_t byte(const Page& p, std::size_t at) { return static_cast<unsigned char>(p[at]); }
    static std::string_view first(const Page& p) { return {p.data() + 4, byte(p, 1) | byte(p, 2) << 8}; }
    template <class Visit>
    static void walk(const Page& p, const Visit& visit) {  // (until it says false)
        std::string name;
        for (std::size_t at = 0; at < p.size();) {
            const std::size_t rest = byte(p, at + 1) | byte(p, at + 2) << 8;
            name.resize(byte(p, at));
            name.append(p.data() + at + 4, rest);
            if (!visit(name, static_cast<std::uint8_t>(p[at + 3]))) return;
            at += 4 + rest;
        }
    }
    std::vector<Page> pages_;
    std::size_t count_ = 0;
};

// One open pack: where each of its files is ("minecraft/worldgen/noise/x.json" -> 0 the pack itself, n its n-th overlay).
struct Pack {
    fs::path path;
    PackInfo info;
    std::optional<ZipArchive> zip;
    std::vector<std::string> prefixes{""};  // "" and the active overlays' folders ("name/"), a later one over an earlier
    FileNames files;
    std::vector<std::pair<std::regex, std::regex>> blocked;  // pack.mcmeta's filter: namespace, path

    [[nodiscard]] std::optional<std::string> read(const std::string& key) const {
        const std::optional<std::uint8_t> at = files.find(key);
        if (!at) return std::nullopt;
        const std::string name = prefixes[*at] + "data/" + key;
        if (zip) return zip->readText(name);
        const auto bytes = readWholeFile(path / pathFromUtf8(name));
        return bytes ? std::optional<std::string>(std::string(bytes->begin(), bytes->end())) : std::nullopt;
    }
    [[nodiscard]] bool blocks(const std::string& ns, const std::string& rel) const {
        return std::any_of(blocked.begin(), blocked.end(), [&](const auto& b) { return std::regex_match(ns, b.first) && std::regex_match(rel, b.second); });
    }
};

}  // namespace

struct Stack {
    std::string root;  // "<dataRoot>/data/"
    std::vector<std::shared_ptr<const Pack>> packs;  // lowest first
};

namespace {

std::mutex g_mutex;
std::shared_ptr<const Stack> g_stack;
std::uint64_t g_revision = 0, g_uses = 0;

std::shared_ptr<const Stack> current() {
    const std::lock_guard<std::mutex> lock(g_mutex);
    return g_stack;
}

// pack.mcmeta's own words: a number or [major, minor], of which the major counts here.
std::optional<int> formatNumber(const json& v) {
    if (v.is_number()) return static_cast<int>(v.get<double>());  // (129.0 is 129, as the game reads it)
    if (v.is_array() && !v.empty() && v[0].is_number()) return static_cast<int>(v[0].get<double>());
    return std::nullopt;
}

// {min_format, max_format}, or the older pack_format / supported_formats / formats.
std::pair<std::optional<int>, std::optional<int>> formats(const json& of, const char* rangeKey) {
    std::optional<int> low = of.contains("min_format") ? formatNumber(of["min_format"]) : std::nullopt;
    std::optional<int> high = of.contains("max_format") ? formatNumber(of["max_format"]) : std::nullopt;
    if (!low && !high && of.contains(rangeKey)) {
        const json& r = of[rangeKey];
        if (r.is_number_integer()) low = high = r.get<int>();
        else if (r.is_array() && r.size() == 2) low = formatNumber(r[0]), high = formatNumber(r[1]);
        else if (r.is_object()) low = formatNumber(r.value("min_inclusive", json())), high = formatNumber(r.value("max_inclusive", json()));
    }
    if (!low && !high && of.contains("pack_format")) low = high = formatNumber(of["pack_format"]);
    return {low, high};
}

// Whether they take in this version. nullopt: it says nothing.
std::optional<bool> fits(const json& of, const char* rangeKey) {
    const auto [low, high] = formats(of, rangeKey);
    if (!low && !high) return std::nullopt;
    return (!low || *low <= kDataFormat) && (!high || *high >= kDataFormat);
}

std::string plainText(const json& v) {
    if (v.is_string()) return v.get<std::string>();
    std::string out;
    if (v.is_array()) for (const json& part : v) out += plainText(part);
    if (v.is_object()) {
        out = v.value("text", std::string());
        if (v.contains("extra")) out += plainText(v["extra"]);
    }
    return out;
}

json metaOf(const fs::path& pack, const std::optional<ZipArchive>& zip) {
    std::optional<std::string> text;
    if (zip) {
        text = zip->readText("pack.mcmeta");
    } else if (const auto bytes = readWholeFile(pack / "pack.mcmeta")) {
        text = std::string(bytes->begin(), bytes->end());
    }
    return text ? json::parse(*text, nullptr, false) : json(json::value_t::discarded);
}

bool isZip(const fs::path& p) {
    const std::string e = utf8FromPath(p.extension());
    return e == ".zip" || e == ".ZIP" || e == ".Zip";
}

PackInfo describe(const fs::path& path, const std::optional<ZipArchive>& zip, const json& meta) {
    PackInfo info;
    info.path = path;
    if (!meta.is_object() || !meta.contains("pack") || !meta["pack"].is_object()) {
        info.problem = isZip(path) && !zip ? "not a .zip that can be read" : "no pack.mcmeta at its top";
        return info;
    }
    info.usable = true;
    info.description = plainText(meta["pack"].value("description", json()));
    if (const auto [low, high] = formats(meta["pack"], "supported_formats"); !low && !high) {
        info.problem = "it does not say what version it is for: it may not work";
    } else if (high && *high < kDataFormat) {
        info.problem = "made for an older version (data format " + std::to_string(*high) + ", this is " + std::to_string(kDataFormat) + "): it may not work";
    } else if (low && *low > kDataFormat) {
        info.problem = "made for a newer version (data format " + std::to_string(*low) + ", this is " + std::to_string(kDataFormat) + "): it may not work";
    }
    return info;
}

// The packs that are open, for the next who wants one: the world's generator and its functions read the same files.
std::mutex g_openMutex;
std::vector<std::pair<std::string, std::weak_ptr<const Pack>>> g_open;

std::string openKey(const fs::path& path) {  // "": a folder (what is in it may have changed unseen)
    std::error_code ec;
    const auto size = isZip(path) ? fs::file_size(path, ec) : 0;
    return isZip(path) && !ec ? utf8FromPath(path) + "|" + std::to_string(size) + "|" + std::to_string(writtenSecond(path)) : std::string();
}

std::shared_ptr<const Pack> alreadyOpen(const std::string& key) {
    const std::lock_guard<std::mutex> lock(g_openMutex);
    std::erase_if(g_open, [](const auto& p) { return p.second.expired(); });
    for (const auto& [name, pack] : g_open) {
        if (!key.empty() && name == key) return pack.lock();
    }
    return nullptr;
}

std::shared_ptr<const Pack> openPack(const fs::path& path) {
    const std::string openAs = openKey(path);
    if (auto kept = alreadyOpen(openAs)) return kept;
    const auto made = std::make_shared<Pack>();
    Pack& pack = *made;
    pack.path = path;
    if (isZip(path)) pack.zip = ZipArchive::open(path);
    const json meta = metaOf(path, pack.zip);
    pack.info = describe(path, pack.zip, meta);
    const PackInfo& info = pack.info;
    if (!info.problem.empty()) log::line("data pack %s: %s\n", utf8FromPath(path.filename()).c_str(), info.problem.c_str());
    if (!info.usable) return nullptr;

    try {  // (a pack's own words: a wrong type or a bad pattern must not end the game)
        if (meta.contains("overlays")) {
            for (const json& o : meta["overlays"].value("entries", json::array())) {
                const std::string dir = o.value("directory", std::string());
                if (!dir.empty() && dir.find("..") == std::string::npos && fits(o, "formats").value_or(false) && pack.prefixes.size() < 250) pack.prefixes.push_back(dir + "/");
            }
        }
        if (meta.contains("filter")) {
            for (const json& b : meta["filter"].value("block", json::array())) {
                pack.blocked.emplace_back(std::regex(b.value("namespace", std::string(".*"))), std::regex(b.value("path", std::string(".*"))));
            }
        }
    } catch (const std::exception& e) {
        log::line("data pack %s: pack.mcmeta: %s\n", utf8FromPath(path.filename()).c_str(), e.what());
    }

    std::map<std::string, std::uint8_t> files;
    const std::vector<std::string> names = pack.zip ? pack.zip->entryNames() : std::vector<std::string>();
    for (std::size_t i = 0; i < pack.prefixes.size(); ++i) {
        const std::string start = pack.prefixes[i] + "data/";
        const auto add = [&](std::string key) {
            std::replace(key.begin(), key.end(), '\\', '/');  // (Windows separators, from the folder walk)
            files[std::move(key)] = static_cast<std::uint8_t>(i);
        };
        if (pack.zip) {
            for (const std::string& name : names) {
                if (name.size() > start.size() && name.back() != '/' && name.rfind(start, 0) == 0) add(name.substr(start.size()));
            }
        } else {
            const fs::path top = path / pathFromUtf8(pack.prefixes[i]) / "data";
            std::error_code ec;
            for (fs::recursive_directory_iterator it(top, ec), end; !ec && it != end; it.increment(ec)) {
                std::error_code none;
                if (it->is_regular_file(none)) add(utf8FromPath(it->path().lexically_relative(top)));
            }
        }
    }
    pack.files = FileNames(files);
    if (!openAs.empty()) {
        const std::lock_guard<std::mutex> lock(g_openMutex);
        g_open.emplace_back(openAs, made);
    }
    return made;
}

// "<root>/data/minecraft/worldgen/noise/terralith:a/b.json" -> ns "terralith", rel "worldgen/noise/a/b.json". False: not under the data.
bool split(const Stack& s, const fs::path& file, std::string& ns, std::string& rel) {
    const std::string text = file.generic_string();
    if (text.size() <= s.root.size() || text.compare(0, s.root.size(), s.root) != 0) return false;
    const std::size_t slash = text.find('/', s.root.size());
    if (slash == std::string::npos) return false;
    ns = text.substr(s.root.size(), slash - s.root.size());
    rel = text.substr(slash + 1);
    if (const std::size_t colon = rel.find(':'); colon != std::string::npos) {
        const std::size_t before = rel.rfind('/', colon);
        const std::size_t from = before == std::string::npos ? 0 : before + 1;
        ns = rel.substr(from, colon - from);
        rel.erase(from, colon - from + 1);
    }
    return true;
}

std::optional<std::string> gameFile(const fs::path& file) {
    const auto bytes = readWholeFile(file);
    return bytes ? std::optional<std::string>(std::string(bytes->begin(), bytes->end())) : std::nullopt;
}

bool isTag(const std::string& rel) { return rel.rfind("tags/", 0) == 0; }

// Every file of one tag, the lowest first, as one.
std::optional<std::string> mergedTag(const Stack& s, const std::string& ns, const std::string& rel, const std::optional<std::string>& game) {
    json values = json::array();
    bool any = false;
    const auto take = [&](const std::string& text) {
        const json doc = json::parse(text, nullptr, false);
        if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return;
        any = true;
        const auto replace = doc.find("replace");
        if (replace != doc.end() && replace->is_boolean() && replace->get<bool>()) values = json::array();
        for (const json& v : doc["values"]) values.push_back(v);
    };
    if (game) take(*game);
    for (const auto& p : s.packs) {
        if (p->blocks(ns, rel)) values = json::array(), any = false;
        if (const auto text = p->read(ns + "/" + rel)) take(*text);
    }
    if (!any) return std::nullopt;
    return json{{"values", std::move(values)}}.dump();
}

}  // namespace

PackInfo inspect(const fs::path& pack) {
    if (const auto open = alreadyOpen(openKey(pack))) return open->info;
    std::optional<ZipArchive> zip;
    if (isZip(pack)) zip = ZipArchive::open(pack);
    return describe(pack, zip, metaOf(pack, zip));
}

std::vector<fs::path> discover(const fs::path& folder) {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code none;
        if ((it->is_directory(none) && fs::exists(it->path() / "pack.mcmeta", none)) || (it->is_regular_file(none) && isZip(it->path()))) out.push_back(it->path());
    }
    std::sort(out.begin(), out.end());
    return out;
}

Set::Set(const std::vector<fs::path>& lowestFirst) {
    auto stack = std::make_shared<Stack>();
    for (const fs::path& path : lowestFirst) {
        if (auto pack = openPack(path)) stack->packs.push_back(std::move(pack));
    }
    stack_ = std::move(stack);
}

std::string unread(const fs::path& path) {
    // ponytail: the kinds known not to be read; a kind added to the game later is not listed until it is added here.
    static constexpr const char* kUnread[] = {"worldgen/configured_carver",
                                              "wolf_sound_variant", "cat_sound_variant", "cow_sound_variant", "pig_sound_variant", "chicken_sound_variant",
                                              "enchantment_provider"};
    const std::shared_ptr<const Pack> pack = openPack(path);
    if (!pack) return {};
    std::set<std::string> found;
    pack->files.each([&](const std::string& key, std::uint8_t) {
        const std::size_t slash = key.find('/');
        if (slash == std::string::npos || !key.ends_with(".json") || key == "minecraft/dimension/overworld.json" || key == "minecraft/dimension/the_nether.json" || key == "minecraft/dimension/the_end.json" || key == "minecraft/enchantment_provider/mob_spawn_equipment.json") return;
        for (const char* kind : kUnread) {
            const std::size_t n = std::string_view(kind).size();
            if (key.compare(slash + 1, n, kind) == 0 && key.size() > slash + 1 + n && key[slash + 1 + n] == '/') found.insert(kind);
        }
    });
    std::string out;
    for (const std::string& kind : found) out += (out.empty() ? "" : ", ") + kind;
    return out;
}

std::map<std::string, std::vector<std::string>> Set::files(std::string_view folder, std::string_view ending) const {
    std::map<std::string, std::vector<std::string>> out;
    if (!stack_) return out;
    const std::string within = std::string(folder) + "/";
    for (const auto& p : stack_->packs) {
        for (auto it = out.begin(); it != out.end();) {
            const std::size_t colon = it->first.find(':');
            it = p->blocks(it->first.substr(0, colon), within + it->first.substr(colon + 1) + std::string(ending)) ? out.erase(it) : std::next(it);
        }
        p->files.each([&](const std::string& key, std::uint8_t) {
            const std::size_t slash = key.find('/');
            if (slash == std::string::npos || key.compare(slash + 1, within.size(), within) != 0 || key.size() < ending.size() ||
                key.compare(key.size() - ending.size(), ending.size(), ending) != 0) {
                return;
            }
            const std::size_t from = slash + 1 + within.size();
            if (auto text = p->read(key)) out[key.substr(0, slash) + ":" + key.substr(from, key.size() - from - ending.size())].push_back(std::move(*text));
        });
    }
    return out;
}

std::vector<std::string> Set::names(std::string_view folder, std::string_view ending) const {
    std::set<std::string> out;
    if (!stack_) return {};
    const std::string within = std::string(folder) + "/";
    for (const auto& p : stack_->packs) {
        std::erase_if(out, [&](const std::string& id) {
            const std::size_t colon = id.find(':');
            return p->blocks(id.substr(0, colon), within + id.substr(colon + 1) + std::string(ending));
        });
        p->files.each([&](const std::string& key, std::uint8_t) {
            const std::size_t slash = key.find('/');
            if (slash == std::string::npos || key.compare(slash + 1, within.size(), within) != 0 || !key.ends_with(ending)) return;
            const std::size_t from = slash + 1 + within.size();
            if (key.size() >= from + ending.size()) out.insert(key.substr(0, slash) + ":" + key.substr(from, key.size() - from - ending.size()));
        });
    }
    return {out.begin(), out.end()};
}

std::optional<std::string> Set::read(const std::string& ns, const std::string& rel) const {
    if (!stack_) return std::nullopt;
    for (auto p = stack_->packs.rbegin(); p != stack_->packs.rend(); ++p) {
        if (auto text = (*p)->read(ns + "/" + rel)) return text;
        if ((*p)->blocks(ns, rel)) break;
    }
    return std::nullopt;
}

void use(const fs::path& dataRoot, const std::vector<fs::path>& lowestFirst) {
    auto stack = std::make_shared<Stack>();
    stack->root = dataRoot.generic_string() + "/data/";
    for (const fs::path& path : lowestFirst) {
        if (auto pack = openPack(path)) {
            log::line("data pack %s: %zu files\n", utf8FromPath(path.filename()).c_str(), pack->files.size());
            stack->packs.push_back(std::move(pack));
        }
    }
    const std::lock_guard<std::mutex> lock(g_mutex);
    g_revision = stack->packs.empty() ? 0 : ++g_uses;
    g_stack = stack->packs.empty() ? nullptr : std::move(stack);
}

std::uint64_t revision() {
    const std::lock_guard<std::mutex> lock(g_mutex);
    return g_revision;
}

bool active() { return current() != nullptr; }

std::optional<std::string> read(const fs::path& file) {
    const std::shared_ptr<const Stack> s = current();
    std::string ns, rel;
    if (!s || !split(*s, file, ns, rel)) return gameFile(file);
    const fs::path game = pathFromUtf8(s->root + ns + "/" + rel);
    if (isTag(rel)) return mergedTag(*s, ns, rel, gameFile(game));
    const std::string key = ns + "/" + rel;
    for (auto p = s->packs.rbegin(); p != s->packs.rend(); ++p) {
        if (auto text = (*p)->read(key)) return text;
        if ((*p)->blocks(ns, rel)) return std::nullopt;
    }
    return gameFile(game);
}

bool exists(const fs::path& file) {
    const std::shared_ptr<const Stack> s = current();
    std::string ns, rel;
    if (!s || !split(*s, file, ns, rel)) return bundle::isFile(file) || bundle::isFolder(file);
    for (auto p = s->packs.rbegin(); p != s->packs.rend(); ++p) {
        if ((*p)->files.find(ns + "/" + rel)) return true;
        if ((*p)->blocks(ns, rel)) return false;
    }
    const fs::path game = pathFromUtf8(s->root + ns + "/" + rel);
    return bundle::isFile(game) || bundle::isFolder(game);
}

bool provided(const fs::path& file) {
    const std::shared_ptr<const Stack> s = current();
    std::string ns, rel;
    if (!s || !split(*s, file, ns, rel)) return false;
    for (auto p = s->packs.rbegin(); p != s->packs.rend(); ++p) {
        if ((*p)->files.find(ns + "/" + rel)) return true;
        if ((*p)->blocks(ns, rel)) return false;
    }
    return false;
}

fs::path in(const fs::path& folder, std::string_view name, std::string_view ending) {
    std::string out = utf8FromPath(folder);
    out += '/';
    out += name;
    out += ending;
    return pathFromUtf8(out);
}

std::vector<fs::path> list(const fs::path& folder, std::string_view ending) {
    std::map<std::string, fs::path> found;  // by id
    const auto ends = [&](const std::string& name) { return name.size() > ending.size() && name.compare(name.size() - ending.size(), ending.size(), ending) == 0; };
    std::error_code ec;
    if (const auto bundled = bundle::list(folder)) {
        const std::string at = utf8FromPath(folder) + "/";
        for (const std::string& name : *bundled) {
            if (!ends(name.substr(name.rfind('/') + 1))) continue;
            fs::path file = pathFromUtf8(at + name);
            std::string id = idOf(folder, file);
            found.emplace(std::move(id), std::move(file));
        }
    } else for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code none;
        if (!it->is_regular_file(none) || !ends(utf8FromPath(it->path().filename()))) continue;
        found.emplace(idOf(folder, it->path()), it->path());
    }
    const std::shared_ptr<const Stack> s = current();
    std::string ns, rel;
    if (s && split(*s, folder / "x", ns, rel)) {
        const std::string within = rel.substr(0, rel.size() - 1);  // "worldgen/noise/"
        for (const auto& p : s->packs) {
            for (auto it = found.begin(); it != found.end();) {  // (its filter takes away what is under it)
                const std::size_t colon = it->first.find(':');
                it = p->blocks(it->first.substr(0, colon), within + it->first.substr(colon + 1) + std::string(ending)) ? found.erase(it) : std::next(it);
            }
            p->files.each([&](const std::string& key, std::uint8_t) {
                const std::size_t slash = key.find('/');
                if (slash == std::string::npos || key.compare(slash + 1, within.size(), within) != 0 || !ends(key)) return;
                const std::string space = key.substr(0, slash), name = key.substr(slash + 1 + within.size());
                const std::string id = space + ":" + name.substr(0, name.size() - ending.size());
                found[id] = in(folder, space == "minecraft" ? name : space + ":" + name, "");
            });
        }
    }
    std::vector<fs::path> out;
    out.reserve(found.size());
    for (auto& [id, path] : found) out.push_back(std::move(path));
    return out;
}

std::string idOf(const fs::path& folder, const fs::path& file) {
    // (By the text: lexically_relative gives nothing on Windows for "x:y" within a path, which it takes for a drive.)
    const std::string from = folder.generic_string() + "/", at = file.generic_string();
    std::string name = at.rfind(from, 0) == 0 ? at.substr(from.size()) : file.filename().generic_string();
    const std::size_t dot = name.rfind('.');
    if (dot != std::string::npos) name.erase(dot);
    return name.find(':') == std::string::npos ? "minecraft:" + name : name;
}

}  // namespace falcon::datapacks
