#include "falcon/assets/data_packs.hpp"

#include "falcon/assets/resource_source.hpp"
#include "falcon/assets/zip_archive.hpp"
#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <unordered_map>

namespace falcon::datapacks {
namespace {
namespace fs = std::filesystem;
using nlohmann::json;

// One open pack: where each of its files is ("minecraft/worldgen/noise/x.json" -> 0 the pack itself, n its n-th overlay).
struct Pack {
    fs::path path;
    std::optional<ZipArchive> zip;
    std::vector<std::string> prefixes{""};  // "" and the active overlays' folders ("name/"), a later one over an earlier
    std::unordered_map<std::string, std::uint8_t> files;
    std::vector<std::pair<std::regex, std::regex>> blocked;  // pack.mcmeta's filter: namespace, path

    [[nodiscard]] std::optional<std::string> read(const std::string& key) const {
        const auto it = files.find(key);
        if (it == files.end()) return std::nullopt;
        const std::string name = prefixes[it->second] + "data/" + key;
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
    std::vector<Pack> packs;  // lowest first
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

// Whether {min_format, max_format} (or the older pack_format / supported_formats / formats) take in this version. nullopt: it says nothing.
std::optional<bool> fits(const json& of, const char* rangeKey) {
    std::optional<int> low = of.contains("min_format") ? formatNumber(of["min_format"]) : std::nullopt;
    std::optional<int> high = of.contains("max_format") ? formatNumber(of["max_format"]) : std::nullopt;
    if (!low && !high && of.contains(rangeKey)) {
        const json& r = of[rangeKey];
        if (r.is_number_integer()) low = high = r.get<int>();
        else if (r.is_array() && r.size() == 2) low = formatNumber(r[0]), high = formatNumber(r[1]);
        else if (r.is_object()) low = formatNumber(r.value("min_inclusive", json())), high = formatNumber(r.value("max_inclusive", json()));
    }
    if (!low && !high && of.contains("pack_format")) low = high = formatNumber(of["pack_format"]);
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
    if (!fits(meta["pack"], "supported_formats").value_or(false)) info.problem = "not made for this version (data format " + std::to_string(kDataFormat) + ")";
    return info;
}

std::optional<Pack> openPack(const fs::path& path) {
    Pack pack;
    pack.path = path;
    if (isZip(path)) pack.zip = ZipArchive::open(path);
    const json meta = metaOf(path, pack.zip);
    const PackInfo info = describe(path, pack.zip, meta);
    if (!info.problem.empty()) log::line("data pack %s: %s\n", utf8FromPath(path.filename()).c_str(), info.problem.c_str());
    if (!info.usable) return std::nullopt;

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

    const std::vector<std::string> names = pack.zip ? pack.zip->entryNames() : std::vector<std::string>();
    for (std::size_t i = 0; i < pack.prefixes.size(); ++i) {
        const std::string start = pack.prefixes[i] + "data/";
        const auto add = [&](std::string key) { pack.files[std::move(key)] = static_cast<std::uint8_t>(i); };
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
    for (auto it = pack.files.begin(); it != pack.files.end();) {  // (Windows separators, from the folder walk)
        if (it->first.find('\\') == std::string::npos) {
            ++it;
            continue;
        }
        std::string key = it->first;
        std::replace(key.begin(), key.end(), '\\', '/');
        const std::uint8_t at = it->second;
        it = pack.files.erase(it);
        pack.files[key] = at;
    }
    return pack;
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
    for (const Pack& p : s.packs) {
        if (p.blocks(ns, rel)) values = json::array(), any = false;
        if (const auto text = p.read(ns + "/" + rel)) take(*text);
    }
    if (!any) return std::nullopt;
    return json{{"values", std::move(values)}}.dump();
}

}  // namespace

PackInfo inspect(const fs::path& pack) {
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
        if (auto pack = openPack(path)) stack->packs.push_back(std::move(*pack));
    }
    stack_ = std::move(stack);
}

std::string unread(const fs::path& path) {
    // ponytail: the kinds known not to be read; a kind added to the game later is not listed until it is added here.
    static constexpr const char* kUnread[] = {"worldgen/configured_carver",
                                              "wolf_sound_variant", "cat_sound_variant", "cow_sound_variant", "pig_sound_variant", "chicken_sound_variant",
                                              "enchantment_provider"};
    const std::optional<Pack> pack = openPack(path);
    if (!pack) return {};
    std::set<std::string> found;
    for (const auto& [key, at] : pack->files) {
        const std::size_t slash = key.find('/');
        if (slash == std::string::npos || !key.ends_with(".json") || key == "minecraft/dimension/overworld.json" || key == "minecraft/dimension/the_nether.json" || key == "minecraft/dimension/the_end.json" || key == "minecraft/enchantment_provider/mob_spawn_equipment.json") continue;
        for (const char* kind : kUnread) {
            const std::size_t n = std::string_view(kind).size();
            if (key.compare(slash + 1, n, kind) == 0 && key.size() > slash + 1 + n && key[slash + 1 + n] == '/') found.insert(kind);
        }
    }
    std::string out;
    for (const std::string& kind : found) out += (out.empty() ? "" : ", ") + kind;
    return out;
}

std::map<std::string, std::vector<std::string>> Set::files(std::string_view folder, std::string_view ending) const {
    std::map<std::string, std::vector<std::string>> out;
    if (!stack_) return out;
    const std::string within = std::string(folder) + "/";
    for (const Pack& p : stack_->packs) {
        for (auto it = out.begin(); it != out.end();) {
            const std::size_t colon = it->first.find(':');
            it = p.blocks(it->first.substr(0, colon), within + it->first.substr(colon + 1) + std::string(ending)) ? out.erase(it) : std::next(it);
        }
        for (const auto& [key, at] : p.files) {
            const std::size_t slash = key.find('/');
            if (slash == std::string::npos || key.compare(slash + 1, within.size(), within) != 0 || key.size() < ending.size() ||
                key.compare(key.size() - ending.size(), ending.size(), ending) != 0) {
                continue;
            }
            const std::size_t from = slash + 1 + within.size();
            if (auto text = p.read(key)) out[key.substr(0, slash) + ":" + key.substr(from, key.size() - from - ending.size())].push_back(std::move(*text));
        }
    }
    return out;
}

std::optional<std::string> Set::read(const std::string& ns, const std::string& rel) const {
    if (!stack_) return std::nullopt;
    for (auto p = stack_->packs.rbegin(); p != stack_->packs.rend(); ++p) {
        if (auto text = p->read(ns + "/" + rel)) return text;
        if (p->blocks(ns, rel)) break;
    }
    return std::nullopt;
}

void use(const fs::path& dataRoot, const std::vector<fs::path>& lowestFirst) {
    auto stack = std::make_shared<Stack>();
    stack->root = dataRoot.generic_string() + "/data/";
    for (const fs::path& path : lowestFirst) {
        if (auto pack = openPack(path)) {
            log::line("data pack %s: %zu files\n", utf8FromPath(path.filename()).c_str(), pack->files.size());
            stack->packs.push_back(std::move(*pack));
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
        if (auto text = p->read(key)) return text;
        if (p->blocks(ns, rel)) return std::nullopt;
    }
    return gameFile(game);
}

bool exists(const fs::path& file) {
    const std::shared_ptr<const Stack> s = current();
    std::string ns, rel;
    std::error_code ec;
    if (!s || !split(*s, file, ns, rel)) return fs::exists(file, ec);
    for (auto p = s->packs.rbegin(); p != s->packs.rend(); ++p) {
        if (p->files.count(ns + "/" + rel) != 0) return true;
        if (p->blocks(ns, rel)) return false;
    }
    return fs::exists(pathFromUtf8(s->root + ns + "/" + rel), ec);
}

bool provided(const fs::path& file) {
    const std::shared_ptr<const Stack> s = current();
    std::string ns, rel;
    if (!s || !split(*s, file, ns, rel)) return false;
    for (auto p = s->packs.rbegin(); p != s->packs.rend(); ++p) {
        if (p->files.count(ns + "/" + rel) != 0) return true;
        if (p->blocks(ns, rel)) return false;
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
    for (fs::recursive_directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code none;
        if (!it->is_regular_file(none) || !ends(utf8FromPath(it->path().filename()))) continue;
        found.emplace(idOf(folder, it->path()), it->path());
    }
    const std::shared_ptr<const Stack> s = current();
    std::string ns, rel;
    if (s && split(*s, folder / "x", ns, rel)) {
        const std::string within = rel.substr(0, rel.size() - 1);  // "worldgen/noise/"
        for (const Pack& p : s->packs) {
            for (auto it = found.begin(); it != found.end();) {  // (its filter takes away what is under it)
                const std::size_t colon = it->first.find(':');
                it = p.blocks(it->first.substr(0, colon), within + it->first.substr(colon + 1) + std::string(ending)) ? found.erase(it) : std::next(it);
            }
            for (const auto& [key, at] : p.files) {
                const std::size_t slash = key.find('/');
                if (slash == std::string::npos || key.compare(slash + 1, within.size(), within) != 0 || !ends(key)) continue;
                const std::string space = key.substr(0, slash), name = key.substr(slash + 1 + within.size());
                const std::string id = space + ":" + name.substr(0, name.size() - ending.size());
                found[id] = in(folder, space == "minecraft" ? name : space + ":" + name, "");
            }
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
