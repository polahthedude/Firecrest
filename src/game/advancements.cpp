#include "falcon/assets/data_packs.hpp"
#include "falcon/assets/file_bundle.hpp"
#include "falcon/game/advancements.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <optional>
#include <sstream>
#include <system_error>

namespace falcon {
namespace {

std::string withoutNamespace(const std::string& id) { return id.compare(0, 10, "minecraft:") == 0 ? id.substr(10) : id; }

std::optional<nlohmann::json> readJson(const std::filesystem::path& file) {
    std::istringstream in = datapacks::open(file);
    if (!in) return std::nullopt;
    std::stringstream text;
    text << in.rdbuf();
    nlohmann::json json = nlohmann::json::parse(text.str(), nullptr, false);
    if (json.is_discarded()) return std::nullopt;
    return json;
}

// What a tag (or a name) of a kind (item, block, entity_type) stands for: "ns:stone" is itself, "#ns:logs" is every item of that tag (tags may name other tags).
void collectItems(const std::filesystem::path& dataDir, const std::string& entry, std::set<std::string>& out, int depth = 0, const char* kind = "item") {
    if (entry.empty() || depth > 6) return;
    if (entry[0] != '#') {
        out.insert(withoutNamespace(entry));
        return;
    }
    const std::string name = withoutNamespace(entry.substr(1));
    for (const std::string& folder : {std::string(kind), std::string(kind) + "s"}) {
        const auto json = readJson(dataDir / "minecraft" / "tags" / folder / (name + ".json"));
        if (!json || !json->contains("values") || !(*json)["values"].is_array()) continue;
        for (const auto& value : (*json)["values"]) {
            if (value.is_string()) collectItems(dataDir, value.get<std::string>(), out, depth + 1, kind);
            else if (value.is_object() && value.contains("id") && value["id"].is_string()) collectItems(dataDir, value["id"].get<std::string>(), out, depth + 1, kind);
        }
        return;
    }
}

void collectItemsOf(const std::filesystem::path& dataDir, const nlohmann::json& value, std::set<std::string>& out) {
    if (value.is_string()) collectItems(dataDir, value.get<std::string>(), out);
    else if (value.is_array()) {
        for (const auto& v : value) {
            if (v.is_string()) collectItems(dataDir, v.get<std::string>(), out);
        }
    }
}

using Condition = AdvancementCondition;

Condition never() {
    Condition c;
    c.op = Condition::Op::Any;  // (any of nothing)
    return c;
}

Condition has(std::string path, std::set<std::string> values) {
    Condition c;
    c.op = Condition::Op::Has;
    c.path = std::move(path);
    c.values.assign(values.begin(), values.end());
    return c;
}

// The names a string or a list of them gives; `key` says of what ("items", "blocks" and "entity_type" may be tags).
std::set<std::string> namesOf(const std::filesystem::path& dataDir, const nlohmann::json& v, const std::string& key) {
    const char* kind = key == "items" ? "item" : key == "blocks" ? "block" : key == "entity_type" ? "entity_type" : nullptr;
    std::set<std::string> out;
    for (const nlohmann::json& e : v.is_array() ? v : nlohmann::json::array({v})) {
        if (!e.is_string()) continue;
        if (kind != nullptr) collectItems(dataDir, e.get<std::string>(), out, 0, kind);
        else out.insert(withoutNamespace(e.get<std::string>()));
    }
    return out;
}

// "block": {"blocks": ..., "state": {...}} of the block (dx, dy, dz) from the event's place.
Condition blockCondition(const std::filesystem::path& dataDir, const nlohmann::json& v, int dx, int dy, int dz) {
    Condition all;
    if (!v.is_object()) return never();
    const auto one = [&](std::string property, std::set<std::string> values) {
        Condition c = has(std::move(property), std::move(values));
        c.op = Condition::Op::Block;
        c.dx = static_cast<std::int8_t>(dx), c.dy = static_cast<std::int8_t>(dy), c.dz = static_cast<std::int8_t>(dz);
        all.of.push_back(std::move(c));
    };
    for (const auto& [key, value] : v.items()) {
        if (key == "type") continue;
        if (key == "blocks") one("", namesOf(dataDir, value, key));
        else if (key == "state" && value.is_object()) {
            for (const auto& [property, wanted] : value.items()) one(property, {wanted.is_string() ? wanted.get<std::string>() : wanted.dump()});
        } else return never();
    }
    return all;
}

Condition readAny(const std::filesystem::path& dataDir, const nlohmann::json& v, const std::string& path, const std::string& key);
// (an "all of" one thing is that thing: most criteria are one name five folders deep, and there are hundreds)
Condition readCondition(const std::filesystem::path& dataDir, const nlohmann::json& v, const std::string& path, const std::string& key) {
    Condition c = readAny(dataDir, v, path, key);
    while (c.op == Condition::Op::All && c.of.size() == 1) c = Condition(std::move(c.of[0]));
    c.of.shrink_to_fit();
    return c;
}

Condition readAny(const std::filesystem::path& dataDir, const nlohmann::json& v, const std::string& path, const std::string& key) {
    if (v.is_string()) return has(path, namesOf(dataDir, v, key));
    if (v.is_boolean()) return has(path, {v.get<bool>() ? "true" : "false"});
    Condition out;
    if (v.is_number()) {
        out.op = Condition::Op::Between;
        out.path = path;
        out.lo = out.hi = v.get<double>();
        return out;
    }
    if (v.is_array()) {
        if (key == "banner_patterns") return has(path, {"ominous"});  // (the only banner asked for: a raid captain's)
        if (!v.empty() && std::all_of(v.begin(), v.end(), [](const nlohmann::json& e) { return e.is_string(); })) return has(path, namesOf(dataDir, v, key));
        if (key == "tags") {  // [{"id": "#is_projectile", "expected": true}]
            for (const nlohmann::json& e : v) {
                if (!e.is_object() || !e.contains("id") || !e["id"].is_string()) return never();
                std::string id = e["id"].get<std::string>();
                if (!id.empty() && id[0] == '#') id.erase(0, 1);
                Condition c = has(path, {withoutNamespace(id)});
                if (!e.value("expected", true)) {
                    Condition no;
                    no.op = Condition::Op::Not;
                    no.of.push_back(std::move(c));
                    c = std::move(no);
                }
                out.of.push_back(std::move(c));
            }
            return out;
        }
        if (v.size() == 1) return readCondition(dataDir, v[0], path, key);
        if (key != "victims" && key != "ingredients") return v.empty() ? out : never();
        for (std::size_t i = 0; i < v.size(); ++i) {  // (each its own mob or item: as many of the fact's values as are alike)
            if (std::find(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(i), v[i]) != v.begin() + static_cast<std::ptrdiff_t>(i)) continue;
            Condition c = readCondition(dataDir, v[i], path, key);
            if (c.op != Condition::Op::Has) return never();
            c.need = static_cast<int>(std::count(v.begin(), v.end(), v[i]));
            out.of.push_back(std::move(c));
        }
        return out;
    }
    if (!v.is_object()) return never();
    if (v.contains("type") && v["type"].is_string()) {  // a loot condition
        const std::string type = withoutNamespace(v["type"].get<std::string>());
        if (type == "entity_properties") return v.contains("predicate") ? readCondition(dataDir, v["predicate"], path, key) : out;
        if (type == "match_tool") return v.contains("predicate") ? readCondition(dataDir, v["predicate"], "item", "item") : out;
        if (type == "match_block") return blockCondition(dataDir, v, 0, 0, 0);
        if (type == "inverted" && v.contains("term")) {
            out.op = Condition::Op::Not;
            out.of.push_back(readCondition(dataDir, v["term"], path, key));
            return out;
        }
        if ((type == "any_of" || type == "all_of") && v.contains("terms") && v["terms"].is_array()) {
            if (type == "any_of") out.op = Condition::Op::Any;
            for (const nlohmann::json& term : v["terms"]) out.of.push_back(readCondition(dataDir, term, path, key));
            return out;
        }
        if (type == "location_check" && v.contains("predicate") && v["predicate"].is_object()) {
            for (const auto& [k, value] : v["predicate"].items()) {
                if (k == "block") out.of.push_back(blockCondition(dataDir, value, v.value("offsetX", 0), v.value("offsetY", 0), v.value("offsetZ", 0)));
                else out.of.push_back(readCondition(dataDir, value, "location." + k, k));
            }
            return out;
        }
        return never();
    }
    if (v.empty()) {
        out.op = Condition::Op::Exists;
        out.path = path;
        return out;
    }
    if (std::all_of(v.items().begin(), v.items().end(), [](const auto& e) { return (e.key() == "min" || e.key() == "max") && e.value().is_number(); })) {
        out.op = Condition::Op::Between;
        out.path = path;
        out.lo = v.contains("min") ? v["min"].get<double>() : -1.0e30;
        out.hi = v.contains("max") ? v["max"].get<double>() : 1.0e30;
        return out;
    }
    for (const auto& [name, value] : v.items()) {
        const std::string k = withoutNamespace(name);
        if (k == "item_name") continue;  // (of the ominous banner, known by its pattern)
        if (key == "effects" && value.is_object() && value.empty()) out.of.push_back(has(path, {k}));
        else if (path == "player" && k == "stepping_on" && value.is_object() && value.contains("block")) {
            // (the player walks on powder snow: read as the player's own fact, there being no place of an event)
            out.of.push_back(readCondition(dataDir, value["block"], "player.stepping_on", k));
        } else out.of.push_back(readCondition(dataDir, value, k.rfind("type_specific/", 0) == 0 ? path : path.empty() ? k : path + "." + k, k));
    }
    return out;
}

bool met(const AdvancementDef::Criterion& c, const AdvancementContext& context) {
    if (c.trigger == "tick") return true;
    if (c.trigger == "changed_dimension") return !c.dimension.empty() && c.dimension == context.dimension;
    if (c.trigger == "inventory_changed") {
        if (c.itemSets.empty()) return false;
        for (const std::set<std::string>& wanted : c.itemSets) {
            bool found = false;
            for (const std::string& item : context.items) {
                if (wanted.count(item) != 0) {
                    found = true;
                    break;
                }
            }
            if (!found) return false;
        }
        return true;
    }
    return !context.event.empty() && c.trigger == context.event && c.condition.met(context);
}

// The tidy layout of a tree: a leaf takes the next row, a parent stands in the middle of its first and last child, and every step down is one column across.
void layout(std::vector<AdvancementDef>& defs, int node, int depth, float& nextRow) {
    AdvancementDef& d = defs[static_cast<std::size_t>(node)];
    d.x = static_cast<float>(depth);
    if (d.children.empty()) {
        d.y = nextRow;
        nextRow += 1.0f;
        return;
    }
    for (const int child : d.children) layout(defs, child, depth + 1, nextRow);
    d.y = (defs[static_cast<std::size_t>(d.children.front())].y + defs[static_cast<std::size_t>(d.children.back())].y) / 2.0f;
}

}  // namespace

bool AdvancementCondition::met(const AdvancementContext& context) const {
    const auto listed = [this](const std::string& v) { return std::binary_search(values.begin(), values.end(), v); };
    switch (op) {
        case Op::All: return std::all_of(of.begin(), of.end(), [&](const AdvancementCondition& c) { return c.met(context); });
        case Op::Any: return std::any_of(of.begin(), of.end(), [&](const AdvancementCondition& c) { return c.met(context); });
        case Op::Not: return !of.empty() && !of[0].met(context);
        case Op::Exists: return context.words.count(path) != 0 || context.numbers.count(path) != 0;
        case Op::Between: {
            const auto it = context.numbers.find(path);
            return it != context.numbers.end() && it->second >= lo && it->second <= hi;
        }
        case Op::Has: {
            const auto range = context.words.equal_range(path);
            return std::count_if(range.first, range.second, [&](const auto& w) { return listed(w.second); }) >= need;
        }
        case Op::Block: return context.block && listed(context.block(dx, dy, dz, path));
    }
    return false;
}

AdvancementContext& AdvancementContext::is(const std::string& path, std::string value) {
    if (!value.empty()) words.emplace(path, withoutNamespace(value));
    return *this;
}

std::set<std::string, std::less<>> AdvancementTree::awaited(const std::set<std::string>& progress) const {
    std::set<std::string, std::less<>> out;
    for (const AdvancementDef& d : defs_) {
        if (progress.count(d.id) != 0) continue;
        for (const auto& [name, criterion] : d.criteria) {
            if (out.count(criterion.trigger) == 0 && progress.count(d.id + "#" + name) == 0) out.insert(criterion.trigger);
        }
    }
    return out;
}

namespace {
// "advancements.story.mine_stone": the id, but for the three whose words the language file keeps under another name.
std::string languageKey(const std::string& id) {
    static const std::pair<const char*, const char*> kOther[] = {{"adventure/read_power_of_chiseled_bookshelf", "adventure/read_power_from_chiseled_bookshelf"},
                                                                 {"husbandry/bred_all_animals", "husbandry/breed_all_animals"},
                                                                 {"husbandry/obtain_netherite_hoe", "husbandry/netherite_hoe"}};
    std::string key = "advancements." + id;
    for (const auto& [ours, theirs] : kOther) {
        if (id == ours) key = std::string("advancements.") + theirs;
    }
    std::replace(key.begin(), key.end(), '/', '.');
    return key;
}
}  // namespace

std::string AdvancementDef::titleKey() const { return languageKey(id) + ".title"; }
std::string AdvancementDef::descriptionKey() const { return languageKey(id) + ".description"; }

std::shared_ptr<const AdvancementTree> AdvancementTree::load(const std::filesystem::path& dataDir) {
    auto tree = std::make_shared<AdvancementTree>();
    // (The data folder is the one that holds the namespace folder, or the one that holds data/.)
    const std::filesystem::path base = bundle::isFolder(dataDir / "minecraft" / "advancement") ? dataDir : dataDir / "data";
    const std::filesystem::path root = base / "minecraft" / "advancement";
    // The game's five tabs, then what the world's data packs add anywhere else.
    std::vector<std::pair<std::filesystem::path, const char*>> files;
    for (const char* tab : {"story", "nether", "end", "adventure", "husbandry"}) {
        for (const std::filesystem::path& file : datapacks::list(root / tab)) files.emplace_back(file, tab);
    }
    if (datapacks::active()) {
        for (const std::filesystem::path& file : datapacks::list(root)) {
            const std::string id = withoutNamespace(datapacks::idOf(root, file));
            const std::string folder = id.substr(0, id.find('/'));
            if (folder != "recipes" && folder != "story" && folder != "nether" && folder != "end" && folder != "adventure" && folder != "husbandry") files.emplace_back(file, "");
        }
    }
    for (const auto& [file, tab] : files) {
        const auto json = readJson(file);
        if (!json || !json->contains("display") || !(*json)["display"].is_object()) continue;  // (the recipes have none)
        AdvancementDef d;
        d.id = withoutNamespace(datapacks::idOf(root, file));  // (by the text: fs::relative asks the system for real paths, which the Wii's SD card cannot answer)
        d.tab = tab;
        if (json->contains("parent") && (*json)["parent"].is_string()) d.parent = withoutNamespace((*json)["parent"].get<std::string>());
        const nlohmann::json& display = (*json)["display"];
        if (display.contains("icon") && display["icon"].is_object() && display["icon"].contains("id")) d.icon = withoutNamespace(display["icon"]["id"].get<std::string>());
        if (display.contains("frame") && display["frame"].is_string()) d.frame = display["frame"].get<std::string>();
        if (display.contains("background") && display["background"].is_string()) d.background = withoutNamespace(display["background"].get<std::string>());
        d.hidden = display.value("hidden", false);
        if (d.tab.empty()) {  // (a pack's own: no words in the game's language file)
            const auto words = [&](const char* key) {
                const nlohmann::json t = display.value(key, nlohmann::json());
                return t.is_string() ? t.get<std::string>() : t.is_object() ? t.value("text", t.value("fallback", t.value("translate", std::string()))) : std::string();
            };
            d.title = words("title"), d.description = words("description");
        }
        if (json->contains("criteria") && (*json)["criteria"].is_object()) {
            for (const auto& [name, criterion] : (*json)["criteria"].items()) {
                AdvancementDef::Criterion c;
                c.trigger = withoutNamespace(criterion.value("trigger", std::string()));
                if (criterion.contains("conditions") && criterion["conditions"].is_object()) {
                    const nlohmann::json& conditions = criterion["conditions"];
                    if (conditions.contains("items") && conditions["items"].is_array()) {
                        for (const auto& predicate : conditions["items"]) {
                            if (!predicate.is_object() || !predicate.contains("items")) continue;
                            std::set<std::string> set;
                            collectItemsOf(base, predicate["items"], set);
                            if (!set.empty()) c.itemSets.push_back(std::move(set));
                        }
                    }
                    if (conditions.contains("to") && conditions["to"].is_string()) c.dimension = withoutNamespace(conditions["to"].get<std::string>());
                }
                const bool own = c.trigger == "inventory_changed" || c.trigger == "changed_dimension";
                if (!own && criterion.contains("conditions") && !criterion["conditions"].empty()) c.condition = readCondition(base, criterion["conditions"], "", "");
                d.criteria[name] = std::move(c);
            }
        }
        if (json->contains("requirements") && (*json)["requirements"].is_array()) {
            for (const auto& group : (*json)["requirements"]) {
                std::vector<std::string> names;
                if (group.is_array()) {
                    for (const auto& n : group) {
                        if (n.is_string()) names.push_back(n.get<std::string>());
                    }
                }
                d.requirements.push_back(std::move(names));
            }
        } else {
            for (const auto& [name, c] : d.criteria) d.requirements.push_back({name});  // (no list: every criterion is needed)
        }
        tree->defs_.push_back(std::move(d));
    }
    tree->link();
    for (const int r : tree->roots_) {
        float row = 0.0f;
        layout(tree->defs_, r, 0, row);
    }
    return tree;
}

// The links: children in file order, and a tab for every root.
void AdvancementTree::link() {
    std::map<std::string, int> index;
    for (std::size_t i = 0; i < defs_.size(); ++i) index[defs_[i].id] = static_cast<int>(i);
    for (std::size_t i = 0; i < defs_.size(); ++i) {
        const auto parent = index.find(defs_[i].parent);
        if (defs_[i].parent.empty() || parent == index.end()) roots_.push_back(static_cast<int>(i));
        else defs_[static_cast<std::size_t>(parent->second)].children.push_back(static_cast<int>(i));
    }
}

std::shared_ptr<const AdvancementTree> AdvancementTree::fromDefs(std::vector<AdvancementDef> defs) {
    auto tree = std::make_shared<AdvancementTree>();
    tree->defs_ = std::move(defs);
    for (AdvancementDef& d : tree->defs_) d.children.clear();
    tree->link();
    return tree;
}

int AdvancementTree::indexOf(const std::string& id) const {
    for (std::size_t i = 0; i < defs_.size(); ++i) {
        if (defs_[i].id == id) return static_cast<int>(i);
    }
    return -1;
}

std::vector<int> AdvancementTree::tabOf(int root) const {
    std::vector<int> out;
    std::vector<int> stack{root};
    while (!stack.empty()) {
        const int n = stack.back();
        stack.pop_back();
        out.push_back(n);
        const auto& children = defs_[static_cast<std::size_t>(n)].children;
        for (auto it = children.rbegin(); it != children.rend(); ++it) stack.push_back(*it);
    }
    return out;
}

void AdvancementTree::evaluate(std::set<std::string>& progress, const AdvancementContext& context, const std::function<void(const AdvancementDef&)>& onDone) const {
    for (const AdvancementDef& d : defs_) {
        if (progress.count(d.id) != 0) continue;
        for (const auto& [name, criterion] : d.criteria) {
            if (met(criterion, context)) progress.insert(d.id + "#" + name);
        }
        bool done = !d.requirements.empty();
        for (const auto& group : d.requirements) {
            bool any = false;
            for (const std::string& name : group) any = any || progress.count(d.id + "#" + name) != 0;
            done = done && any;
        }
        if (done) {
            progress.insert(d.id);
            if (onDone) onDone(d);
        }
    }
}

bool AdvancementTree::visible(int index, const std::set<std::string>& progress) const {
    const AdvancementDef& d = defs_[static_cast<std::size_t>(index)];
    if (progress.count(d.id) != 0) return true;
    if (d.hidden) return false;
    if (d.parent.empty()) return true;
    if (progress.count(d.parent) != 0) return true;
    const int p = indexOf(d.parent);
    if (p < 0) return true;
    const AdvancementDef& parent = defs_[static_cast<std::size_t>(p)];
    return parent.parent.empty() || progress.count(parent.parent) != 0;  // (a root's children show at once; the others two steps from what is done)
}

std::pair<int, int> AdvancementTree::count(int root, const std::set<std::string>& progress) const {
    int done = 0, total = 0;
    for (const int n : tabOf(root)) {
        ++total;
        done += progress.count(defs_[static_cast<std::size_t>(n)].id) != 0 ? 1 : 0;
    }
    return {done, total};
}

}  // namespace falcon
