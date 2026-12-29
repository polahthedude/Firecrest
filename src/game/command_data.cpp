#include "falcon/game/command_data.hpp"

#include "falcon/assets/data_packs.hpp"
#include "falcon/assets/resource_source.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/util/text_util.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>

namespace falcon {
namespace {
using nlohmann::json;
namespace fs = std::filesystem;

std::string full(const std::string& id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; }

json readJson(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    return in ? json::parse(in, nullptr, false) : json(json::value_t::discarded);
}

// A function's file as its commands.
DataPacks::Lines linesOf(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream in(text);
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
    lines.shrink_to_fit();
    return std::make_shared<const std::vector<std::string>>(std::move(lines));
}

}  // namespace

void DataPacks::read(const fs::path& folder, const std::set<std::string>& off, const std::vector<std::string>& order) {
    found_.clear(), on_.clear(), paths_.clear(), about_.clear(), functions_.clear(), tags_.clear(), now_.clear(), before_.clear(), nowBytes_ = 0;
    std::vector<std::pair<std::string, fs::path>> packs;
    for (const fs::path& path : datapacks::discover(folder)) packs.emplace_back("file/" + utf8FromPath(path.filename()), path);
    const auto place = [&](const std::string& p) { return std::find(order.begin(), order.end(), p) - order.begin(); };
    std::stable_sort(packs.begin(), packs.end(), [&](const auto& a, const auto& b) { return place(a.first) < place(b.first); });
    for (const auto& [name, path] : packs) {
        found_.push_back(name);
        about_[name] = datapacks::inspect(path).description;
        if (off.count(name) != 0) continue;
        on_.push_back(name);
        paths_.push_back(path);
    }
    set_ = datapacks::Set(paths_);
    functions_ = set_.names("function", ".mcfunction");
    for (const auto& [id, texts] : set_.files("tags/function", ".json")) {
        std::vector<std::string>& list = tags_[id];
        for (const std::string& text : texts) {
            const json doc = json::parse(text, nullptr, false);
            if (!doc.is_object()) continue;
            if (doc.value("replace", false)) list.clear();
            for (const json& v : doc.value("values", json::array())) {
                const std::string name = v.is_string() ? v.get<std::string>() : v.is_object() ? v.value("id", std::string()) : std::string();
                if (!name.empty()) list.push_back(name[0] == '#' ? "#" + full(name.substr(1)) : full(name));
            }
        }
    }
}

const std::string& DataPacks::description(const std::string& pack) const {
    static const std::string none;
    const auto it = about_.find(pack);
    return it != about_.end() ? it->second : none;
}

DataPacks::Lines DataPacks::function(const std::string& name) const {
    const std::string id = full(name);
    if (const auto it = now_.find(id); it != now_.end()) return it->second;
    if (!std::binary_search(functions_.begin(), functions_.end(), id)) return nullptr;
    const auto clock = std::chrono::steady_clock::now();
    if (nowBytes_ > 256 * 1024 && clock - since_ > std::chrono::seconds(10)) before_ = std::move(now_), now_.clear(), nowBytes_ = 0, since_ = clock;
    Lines kept;
    if (const auto old = before_.find(id); old != before_.end()) {
        kept = old->second;
    } else {
        const std::size_t colon = id.find(':');
        const auto text = set_.read(id.substr(0, colon), "function/" + id.substr(colon + 1) + ".mcfunction");
        if (!text) return nullptr;
        kept = linesOf(*text);
    }
    for (const std::string& line : *kept) nowBytes_ += line.size() + sizeof(line);
    return now_.emplace(id, std::move(kept)).first->second;
}

std::vector<std::string> DataPacks::named(const std::string& name) const {
    if (name.empty() || name[0] != '#') return std::binary_search(functions_.begin(), functions_.end(), full(name)) ? std::vector<std::string>{full(name)} : std::vector<std::string>{};
    std::vector<std::string> out;
    std::set<std::string> been;
    const std::function<void(const std::string&)> follow = [&](const std::string& tag) {
        if (!been.insert(tag).second) return;
        const auto it = tags_.find(tag);
        if (it == tags_.end()) return;
        for (const std::string& v : it->second) {
            if (v[0] == '#') follow(v.substr(1));
            else if (std::binary_search(functions_.begin(), functions_.end(), v) && std::find(out.begin(), out.end(), v) == out.end()) out.push_back(v);
        }
    };
    follow(full(name.substr(1)));
    return out;
}

std::vector<std::string> DataPacks::functionNames() const {
    std::vector<std::string> out = functions_;
    for (const auto& [id, list] : tags_) out.push_back("#" + id);
    return out;
}

std::optional<std::string> DataPacks::file(const std::string& kind, const std::string& id) const {
    const std::string name = full(id);
    const std::size_t colon = name.find(':');
    if (name.find("..") != std::string::npos) return std::nullopt;
    return set_.read(name.substr(0, colon), kind + "/" + name.substr(colon + 1) + ".json");
}

std::vector<fs::path> worldDataPacks(const fs::path& worldDir, std::vector<std::string>* all) {
    if (all != nullptr) all->clear();
    if (datapacks::discover(worldDir / "datapacks").empty()) return {};  // (nearly every world: its save is not read for this)
    CommandState state;
    if (const auto bytes = readWholeFile(worldDir / "falcon_save.dat")) {
        const auto root = parseNbt(*bytes);
        const NbtTag* weather = root ? root->get("weather") : nullptr;
        if (const NbtTag* commands = weather != nullptr ? weather->get("Commands") : nullptr) state.fromNbt(*commands);
    }
    DataPacks packs;
    packs.read(worldDir / "datapacks", state.packsOff, state.packOrder);
    if (all != nullptr) *all = packs.found();
    return packs.paths();
}

std::vector<std::string> worldPackNotes(const fs::path& worldDir, const std::vector<fs::path>& packs, bool write) {
    std::vector<std::string> notes;
    std::string now;
    for (const fs::path& pack : packs) {
        const std::string name = utf8FromPath(pack.filename());
        now += name + "\n";
        if (const std::string problem = datapacks::inspect(pack).problem; !problem.empty()) notes.push_back("Data pack " + name + ": " + problem);
        if (const std::string parts = datapacks::unread(pack); !parts.empty()) notes.push_back("Data pack " + name + " has parts this game does not use: " + parts);
    }
    const fs::path file = worldDir / "falcon_packs.txt";
    const auto bytes = readWholeFile(file);
    const std::string before = bytes ? std::string(bytes->begin(), bytes->end()) : std::string();
    if (before == now) return notes;
    if (bytes) {
        notes.push_back("This world's data packs have changed since it was last opened. Its land is made from the packs it has now, so what was built may no longer meet the ground.");
    }
    if (write && (bytes || !now.empty())) std::ofstream(file, std::ios::binary | std::ios::trunc) << now;
    return notes;
}

std::string decorateChat(const std::string& text, const std::function<std::string(const std::string&)>& words, const std::string& sender,
                         const std::string& content, const std::string& target) {
    const json doc = json::parse(text, nullptr, false);
    if (!doc.is_object() || !doc.contains("chat") || !doc["chat"].is_object()) return {};
    const json& chat = doc["chat"];
    std::string key, out;
    std::vector<std::string> with;
    try {
        key = chat.value("translation_key", std::string());
        for (const json& p : chat.value("parameters", json::array())) with.push_back(p == "sender" ? sender : p == "target" ? target : content);
        // ponytail: the named colours and the four letter styles; a "#rrggbb" colour has no section code and is left white.
        if (const json style = chat.value("style", json::object()); style.is_object()) {
            static constexpr const char* kColours[] = {"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray",
                                                       "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"};
            const std::string colour = style.value("color", std::string());
            for (int i = 0; i < 16; ++i)
                if (colour == kColours[i]) out += std::string("\xC2\xA7") + "0123456789abcdef"[i];
            for (const auto& [name, code] : {std::pair{"bold", 'l'}, std::pair{"italic", 'o'}, std::pair{"underlined", 'n'}, std::pair{"strikethrough", 'm'}})
                if (style.value(name, false)) out += std::string("\xC2\xA7") + code;
        }
    } catch (const std::exception&) {  // (a pack's own words: a wrong type must not end the game)
        return {};
    }
    if (key.empty()) return {};
    const std::string format = words(key);
    std::size_t next = 0;
    for (std::size_t i = 0; i < format.size(); ++i) {  // "%s" in turn, "%2$s" by number, "%%"
        if (format[i] != '%' || i + 1 >= format.size()) {
            out += format[i];
        } else if (format[i + 1] == 's') {
            if (next < with.size()) out += with[next++];
            ++i;
        } else if (i + 3 < format.size() && format[i + 2] == '$' && format[i + 3] == 's' && format[i + 1] >= '1' && format[i + 1] <= '9') {
            if (const auto n = static_cast<std::size_t>(format[i + 1] - '1'); n < with.size()) out += with[n];
            i += 3;
        } else {
            out += format[i];
            if (format[i + 1] == '%') ++i;
        }
    }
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
