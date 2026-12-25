#include "falcon/game/command_data.hpp"

#include "falcon/assets/snbt.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>

namespace falcon {
namespace {
using nlohmann::json;
namespace fs = std::filesystem;

std::string full(const std::string& id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; }

json readJson(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return in ? json::parse(in, nullptr, false) : json(json::value_t::discarded);
}

// Every file under <pack>/data/<ns>/<kind>/ with that ending, as "ns:path".
template <class F>
void eachFile(const fs::path& pack, const char* kind, const char* ending, const F& visit) {
    std::error_code ec;
    for (const auto& ns : fs::directory_iterator(pack / "data", ec)) {
        const fs::path root = ns.path() / kind;
        std::error_code none;
        for (const auto& f : fs::recursive_directory_iterator(root, none)) {
            if (f.path().extension() != ending) continue;
            std::string path = f.path().lexically_relative(root).generic_string();
            path.resize(path.size() - std::char_traits<char>::length(ending));
            visit(ns.path().filename().string() + ":" + path, f.path());
        }
    }
}
}  // namespace

void DataPacks::read(const fs::path& folder, const std::set<std::string>& off, const std::vector<std::string>& order) {
    folder_ = folder;
    found_.clear(), on_.clear(), about_.clear(), functions_.clear(), tags_.clear();
    std::error_code ec;
    std::vector<std::string> packs;
    for (const auto& entry : fs::directory_iterator(folder, ec)) {
        std::error_code none;
        if (fs::exists(entry.path() / "pack.mcmeta", none)) packs.push_back("file/" + entry.path().filename().string());
    }
    std::sort(packs.begin(), packs.end());
    const auto place = [&](const std::string& p) { return std::find(order.begin(), order.end(), p) - order.begin(); };
    std::stable_sort(packs.begin(), packs.end(), [&](const std::string& a, const std::string& b) { return place(a) < place(b); });
    for (const std::string& pack : packs) {
        found_.push_back(pack);
        const fs::path root = folder / pack.substr(5);
        const json meta = readJson(root / "pack.mcmeta");
        std::string about;
        if (meta.is_object() && meta.contains("pack") && meta["pack"].is_object()) {
            const json text = meta["pack"].value("description", json());
            about = text.is_string() ? text.get<std::string>() : text.is_object() ? text.value("text", std::string()) : std::string();
        }
        about_[pack] = about;
        if (off.count(pack) != 0) continue;
        on_.push_back(pack);
        eachFile(root, "function", ".mcfunction", [&](const std::string& id, const fs::path& file) {
            std::ifstream in(file, std::ios::binary);
            std::vector<std::string> lines;
            std::string line, joined;
            while (std::getline(in, line)) {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
                line.erase(0, std::min(line.find_first_not_of(" \t"), line.size()));
                if (!line.empty() && line.back() == '\\') {
                    joined += line.substr(0, line.size() - 1);
                    continue;
                }
                joined += line;
                if (!joined.empty() && joined[0] != '#') lines.push_back(joined[0] == '/' ? joined.substr(1) : joined);
                joined.clear();
            }
            functions_[id] = std::move(lines);
        });
        eachFile(root, "tags/function", ".json", [&](const std::string& id, const fs::path& file) {
            const json doc = readJson(file);
            if (!doc.is_object()) return;
            std::vector<std::string>& list = tags_[id];
            if (doc.value("replace", false)) list.clear();
            for (const json& v : doc.value("values", json::array())) {
                const std::string name = v.is_string() ? v.get<std::string>() : v.is_object() ? v.value("id", std::string()) : std::string();
                if (!name.empty()) list.push_back(name[0] == '#' ? "#" + full(name.substr(1)) : full(name));
            }
        });
    }
}

const std::string& DataPacks::description(const std::string& pack) const {
    static const std::string none;
    const auto it = about_.find(pack);
    return it != about_.end() ? it->second : none;
}

const std::vector<std::string>* DataPacks::function(const std::string& id) const {
    const auto it = functions_.find(full(id));
    return it != functions_.end() ? &it->second : nullptr;
}

std::vector<std::string> DataPacks::named(const std::string& name) const {
    if (name.empty() || name[0] != '#') return function(name) != nullptr ? std::vector<std::string>{full(name)} : std::vector<std::string>{};
    std::vector<std::string> out;
    std::set<std::string> been;
    const std::function<void(const std::string&)> follow = [&](const std::string& tag) {
        if (!been.insert(tag).second) return;
        const auto it = tags_.find(tag);
        if (it == tags_.end()) return;
        for (const std::string& v : it->second) {
            if (v[0] == '#') follow(v.substr(1));
            else if (functions_.count(v) != 0 && std::find(out.begin(), out.end(), v) == out.end()) out.push_back(v);
        }
    };
    follow(full(name.substr(1)));
    return out;
}

std::vector<std::string> DataPacks::functionNames() const {
    std::vector<std::string> out;
    for (const auto& [id, lines] : functions_) out.push_back(id);
    for (const auto& [id, list] : tags_) out.push_back("#" + id);
    return out;
}

std::optional<fs::path> DataPacks::file(const std::string& kind, const std::string& id) const {
    const std::string name = full(id);
    const std::size_t colon = name.find(':');
    if (name.find("..") != std::string::npos) return std::nullopt;
    for (auto pack = on_.rbegin(); pack != on_.rend(); ++pack) {
        const fs::path at = folder_ / pack->substr(5) / "data" / name.substr(0, colon) / kind / (name.substr(colon + 1) + ".json");
        std::error_code ec;
        if (fs::exists(at, ec)) return at;
    }
    return std::nullopt;
}

std::map<std::string, fs::path> DataPacks::all(const std::string& kind) const {
    std::map<std::string, fs::path> out;
    for (const std::string& pack : on_) eachFile(folder_ / pack.substr(5), kind.c_str(), ".json", [&](const std::string& id, const fs::path& file) { out[id] = file; });
    return out;
}

std::optional<std::string> fillMacro(const std::string& line, const NbtTag& arguments, std::string& missing) {
    std::string out;
    for (std::size_t i = line.starts_with('$') ? 1 : 0; i < line.size(); ++i) {
        const std::size_t close = line[i] == '$' && i + 1 < line.size() && line[i + 1] == '(' ? line.find(')', i) : std::string::npos;
        if (close == std::string::npos) {
            out += line[i];
            continue;
        }
        const std::string name = line.substr(i + 2, close - i - 2);
        const NbtTag* value = arguments.get(name);
        if (value == nullptr) {
            missing = name;
            return std::nullopt;
        }
        // (MacroFunction.stringify: numbers without their letter, a text without its quotes)
        if (value->type == NbtTag::Type::String) out += value->text;
        else if (value->isInteger()) out += std::to_string(value->integer);
        else if (value->isNumber()) {
            char buf[40];
            std::snprintf(buf, sizeof buf, "%.15g", value->type == NbtTag::Type::Float ? static_cast<double>(static_cast<float>(value->real)) : value->real);
            out += buf;
        } else out += toSnbt(*value);
        i = close;
    }
    return out;
}

json nbtToJson(const NbtTag& tag) {
    if (tag.type == NbtTag::Type::Byte) return tag.integer != 0;  // (SNBT's true and false are bytes; no number of a codec is written as one)
    if (tag.isInteger()) return tag.integer;
    if (tag.isNumber()) return tag.real;
    if (tag.type == NbtTag::Type::String) return tag.text;
    if (tag.type == NbtTag::Type::Compound) {
        json out = json::object();
        for (const auto& [key, value] : tag.fields) out[key] = nbtToJson(value);
        return out;
    }
    json out = json::array();
    for (const NbtTag& v : tag.items) out.push_back(nbtToJson(v));
    for (const std::int64_t n : tag.numbers) out.push_back(n);
    return out;
}

std::optional<double> computeValue(const json& provider, bool integer, const ProviderContext& context, std::string& error) {
    int depth = 0;
    const std::function<std::optional<double>(const json&, bool)> value = [&](const json& p, bool whole) -> std::optional<double> {
        struct Deep {
            int& d;
            explicit Deep(int& n) : d(n) { ++d; }
            ~Deep() { --d; }
        } const deep(depth);
        const auto bad = [&](const std::string& why) {
            if (error.empty()) error = why;
            return std::nullopt;
        };
        if (depth > 32) return bad("Provider nested too deep");
        if (p.is_number()) return whole ? std::trunc(p.get<double>()) : p.get<double>();
        if (p.is_string()) {
            const auto named = context.named ? context.named(p.get<std::string>()) : std::nullopt;
            return named ? value(*named, whole) : bad("Unknown provider: " + p.get<std::string>());
        }
        if (!p.is_object()) return bad("Not a provider: " + p.dump());
        std::string type = p.value("type", std::string());
        if (type.starts_with("minecraft:")) type.erase(0, 10);
        const auto in = [&](const char* key) -> std::optional<double> {
            const auto it = p.find(key);
            return it != p.end() ? value(*it, whole) : bad(std::string("No key ") + key + " in " + p.dump());
        };
        const auto two = [&](const char* a, const char* b, const auto& f) -> std::optional<double> {
            const auto x = in(a), y = x ? in(b) : std::nullopt;
            return y ? std::optional<double>(f(*x, *y)) : std::nullopt;
        };
        const auto one = [&](const auto& f) -> std::optional<double> {
            const auto x = in("input");
            return x ? std::optional<double>(f(*x)) : std::nullopt;
        };
        if (type == "constant") return in("value");
        if (type == "add" || type == "mul" || type == "avg" || type == "max" || type == "min" || type == "length") {
            const auto list = p.find("inputs");
            if (list == p.end() || !list->is_array() || list->empty()) return bad("No inputs in " + p.dump());
            double sum = type == "mul" ? 1.0 : 0.0;
            bool first = true;
            for (const json& item : *list) {
                const auto v = value(item, whole);
                if (!v) return std::nullopt;
                if (type == "mul") sum *= *v;
                else if (type == "length") sum += *v * *v;
                else if (type == "max" || type == "min") sum = first ? *v : type == "max" ? std::max(sum, *v) : std::min(sum, *v);
                else sum += *v;
                first = false;
            }
            if (type == "length") return std::sqrt(sum);
            if (type == "avg") sum /= static_cast<double>(list->size());
            return whole ? std::trunc(sum) : sum;
        }
        if (type == "sub") return two("left", "right", [](double a, double b) { return a - b; });
        if (type == "div" || type == "mod" || type == "floor_div" || type == "floor_mod") {
            const auto a = in("left"), b = a ? in("right") : std::nullopt;
            if (!b) return std::nullopt;
            if (whole && *b == 0.0) return bad("Division by zero");
            if (type == "div") return whole ? std::trunc(*a / *b) : *a / *b;
            if (type == "mod") return std::fmod(*a, *b);
            return type == "floor_div" ? std::floor(*a / *b) : *a - *b * std::floor(*a / *b);
        }
        if (type == "pow") return two("base", "exponent", [whole](double a, double b) { return whole ? std::trunc(std::pow(a, b)) : std::pow(a, b); });
        if (type == "abs") return one([](double v) { return std::fabs(v); });
        if (type == "negate") return one([](double v) { return -v; });
        if (type == "floor") return one([](double v) { return std::floor(v); });
        if (type == "ceil") return one([](double v) { return std::ceil(v); });
        if (type == "round") return one([](double v) { return std::floor(v + 0.5); });
        if (type == "truncate") return one([](double v) { return std::trunc(v); });
        if (type == "sqrt") return one([](double v) { return std::sqrt(v); });
        if (type == "sin") return one([](double v) { return std::sin(v); });
        if (type == "cos") return one([](double v) { return std::cos(v); });
        if (type == "from_int" || type == "from_float") {
            const auto it = p.find("input");
            const auto v = it != p.end() ? value(*it, type == "from_int") : bad("No key input in " + p.dump());
            return v && whole ? std::optional<double>(std::trunc(*v)) : v;
        }
        const double roll = context.random ? context.random() : 0.0;
        if (type == "uniform") return two("min", "max", [&](double lo, double hi) { return whole ? lo + std::floor(roll * (hi - lo + 1.0)) : lo + roll * (hi - lo); });
        if (type == "binomial") {
            const auto n = in("n");
            const auto chance = p.contains("p") ? value(p["p"], false) : std::optional<double>(0.5);
            if (!n || !chance) return std::nullopt;
            int hits = 0;
            for (int i = 0; i < std::min(*n, 100000.0); ++i) hits += (context.random ? context.random() : 0.0) < *chance ? 1 : 0;
            return hits;
        }
        const auto holds = [&](const json& c) { return context.condition && context.condition(c); };
        if (type == "conditional") {
            const char* side = p.contains("condition") && holds(p["condition"]) ? "on_true" : "on_false";
            return p.contains(side) ? value(p[side], whole) : std::optional<double>(0.0);
        }
        if (type == "number_dispatcher") {
            for (const json& c : p.value("cases", json::array())) {
                if (c.is_object() && c.contains("condition") && c.contains("value") && holds(c["condition"])) return value(c["value"], whole);
            }
            return p.contains("default") ? value(p["default"], whole) : std::optional<double>(0.0);
        }
        if (type == "weighted_list") {
            const json list = p.value("distribution", json::array());
            double total = 0.0;
            for (const json& e : list) total += e.value("weight", 1.0);
            double at = roll * total;
            for (const json& e : list) {
                if (at -= e.value("weight", 1.0); at < 0.0 && e.contains("data")) return value(e["data"], whole);
            }
            return bad("Empty weighted list");
        }
        const auto v = context.other ? context.other(p) : std::nullopt;
        return v ? std::optional<double>(whole ? std::trunc(*v) : *v) : bad("Unknown provider: " + type);
    };
    const auto v = value(provider, integer);
    if (v && integer && std::fabs(*v) > 2147483648.0) {
        error = "Integer overflow";
        return std::nullopt;
    }
    return v;
}

double AttributeChange::apply(double value, double usualBase) const {
    // ponytail: what gear adds counts as part of the base here, so a multiplied_base modifier multiplies the gear's share too.
    double total = value + (base ? *base - usualBase : 0.0);
    for (const auto& [id, m] : modifiers) total += m.operation == 0 ? m.amount : 0.0;
    double share = 1.0;
    for (const auto& [id, m] : modifiers) share += m.operation == 1 ? m.amount : 0.0;
    total *= share;
    for (const auto& [id, m] : modifiers) total *= m.operation == 2 ? 1.0 + m.amount : 1.0;
    return total;
}

NbtTag CommandState::toNbt() const {
    using Type = NbtTag::Type;
    const auto real = [](double v) {
        NbtTag t;
        t.type = Type::Double, t.real = v;
        return t;
    };
    const auto texts = [](const auto& list) {
        std::vector<NbtTag> out;
        for (const std::string& s : list) out.push_back(NbtTag::ofString(s));
        return NbtTag::ofList(std::move(out));
    };
    NbtTag out = NbtTag::compound();
    std::vector<NbtTag> list;
    for (const Scheduled& s : scheduled) list.push_back(NbtTag::compound().put("Name", NbtTag::ofString(s.name)).put("At", NbtTag::ofInteger(Type::Long, s.at)));
    if (!list.empty()) out.put("Scheduled", NbtTag::ofList(std::exchange(list, {})));
    NbtTag watches = NbtTag::compound();
    for (const auto& [id, seconds] : stopwatches) watches.put(id, real(seconds + stopwatchClock));
    if (!watches.fields.empty()) out.put("Stopwatches", std::move(watches));
    for (std::size_t d = 0; d < forced.size(); ++d) {
        for (const auto& [x, z] : forced[d]) list.push_back(NbtTag::ofInteger(Type::Long, static_cast<std::int64_t>(x) << 32 | static_cast<std::uint32_t>(z)));
        if (!list.empty()) out.put("Forced" + std::to_string(d), NbtTag::ofList(std::exchange(list, {})));
    }
    if (!packsOff.empty()) out.put("PacksOff", texts(packsOff));
    if (!packOrder.empty()) out.put("PackOrder", texts(packOrder));
    if (!postEffects.empty()) out.put("PostEffects", texts(postEffects));
    if (const auto mine = attributes.find(0); mine != attributes.end() && !mine->second.empty()) {
        NbtTag all = NbtTag::compound();
        for (const auto& [id, change] : mine->second) {
            NbtTag a = NbtTag::compound();
            if (change.base) a.put("base", real(*change.base));
            NbtTag mods = NbtTag::compound();
            for (const auto& [name, m] : change.modifiers) mods.put(name, NbtTag::compound().put("amount", real(m.amount)).put("operation", NbtTag::ofInteger(Type::Int, m.operation)));
            all.put(id, std::move(a.put("modifiers", std::move(mods))));
        }
        out.put("Attributes", std::move(all));
    }
    if (!waypointColor.empty()) out.put("WaypointColor", NbtTag::ofString(waypointColor));
    if (!waypointStyle.empty()) out.put("WaypointStyle", NbtTag::ofString(waypointStyle));
    if (defaultGameMode >= 0) out.put("DefaultGameMode", NbtTag::ofInteger(Type::Int, defaultGameMode));
    return out;
}

void CommandState::fromNbt(const NbtTag& tag) {
    *this = CommandState();
    const auto each = [&](const std::string& key, const auto& visit) {
        if (const NbtTag* list = tag.get(key)) {
            for (const NbtTag& t : list->items) visit(t);
        }
    };
    each("Scheduled", [&](const NbtTag& t) { scheduled.push_back({t.getString("Name"), t.getInt("At")}); });
    if (const NbtTag* watches = tag.get("Stopwatches")) {
        for (const auto& [id, seconds] : watches->fields) stopwatches[id] = seconds.real;
    }
    for (std::size_t d = 0; d < forced.size(); ++d) {
        each("Forced" + std::to_string(d), [&](const NbtTag& t) { forced[d].insert({static_cast<int>(t.integer >> 32), static_cast<int>(static_cast<std::uint32_t>(t.integer))}); });
    }
    each("PacksOff", [&](const NbtTag& t) { packsOff.insert(t.text); });
    each("PackOrder", [&](const NbtTag& t) { packOrder.push_back(t.text); });
    each("PostEffects", [&](const NbtTag& t) { postEffects.insert(t.text); });
    if (const NbtTag* all = tag.get("Attributes")) {
        for (const auto& [id, a] : all->fields) {
            AttributeChange& change = attributes[0][id];
            if (const NbtTag* b = a.get("base")) change.base = b->real;
            if (const NbtTag* mods = a.get("modifiers")) {
                for (const auto& [name, m] : mods->fields) change.modifiers[name] = {m.getDouble("amount"), static_cast<int>(m.getInt("operation"))};
            }
        }
    }
    waypointColor = tag.getString("WaypointColor"), waypointStyle = tag.getString("WaypointStyle");
    defaultGameMode = static_cast<int>(tag.getInt("DefaultGameMode", -1));
}

}  // namespace falcon
