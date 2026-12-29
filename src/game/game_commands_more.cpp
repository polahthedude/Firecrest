// The commands about data packs and their functions, advancements, recipes, attributes, the clock, forced chunks, biomes and the like, and the predicates the commands ask.
#include "falcon/assets/data_packs.hpp"
#include "command_runner.hpp"
#include "falcon/game/dialog_screen.hpp"
#include "falcon/util/log.hpp"
#include "falcon/world/level_summary.hpp"
#include "falcon/world/world_pipeline.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <numbers>

namespace falcon {
namespace {

using nlohmann::json;
constexpr int kServer = -1;             // Source::mob of what no entity runs (a pack's tick function, a schedule)
// How deep functions may call functions. ponytail: the game goes on to max_command_sequence_length; here each level is a real call, about 4 to 5 KB of stack on the
// Wii, whose main thread has 128 KB.
int maxFunctionDepth() {
    static const bool lowMemory = std::getenv("FALCON_LOW_MEM") != nullptr;
    return lowMemory ? 16 : 48;
}

std::string full(const std::string& id) {
    if (id.starts_with('#')) return "#" + full(id.substr(1));
    return id.find(':') == std::string::npos ? "minecraft:" + id : id;
}
std::string number(double v) {  // (Double.toString, near enough: at least one digit after the point)
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.10g", v);
    std::string s = buf;
    if (s.find_first_of(".en") == std::string::npos) s += ".0";
    return s;
}
std::string fixed(double v, int digits) {
    char buf[48];
    std::snprintf(buf, sizeof buf, "%.*f", digits, v);
    return buf;
}
std::string joined(const std::vector<std::string>& list) {
    std::string out;
    for (const std::string& s : list) out += (out.empty() ? "" : ", ") + s;
    return out;
}
int fl(double v) { return static_cast<int>(std::floor(v)); }
double clockNow() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// TimeArgument: "5", "5t", "2s", "1.5d" in ticks.
std::int64_t ticksOf(const std::string& text) {
    const double n = std::atof(text.c_str());
    const char unit = text.empty() ? 't' : text.back();
    return static_cast<std::int64_t>(std::llround(n * (unit == 'd' ? 24000.0 : unit == 's' ? 20.0 : 1.0)));
}

json readJsonFile(const std::filesystem::path& file) {
    std::istringstream in = datapacks::open(file);
    return in ? json::parse(in, nullptr, false) : json(json::value_t::discarded);
}
std::string bareId(const json& v) { return v.is_string() ? stripNamespace(v.get<std::string>()) : std::string(); }
// MinMaxBounds in the data: a number, or {min, max}.
bool within(const json& range, double v) {
    if (range.is_number()) return v == range.get<double>();
    if (!range.is_object()) return true;
    return (!range.contains("min") || !range["min"].is_number() || v >= range["min"].get<double>()) && (!range.contains("max") || !range["max"].is_number() || v <= range["max"].get<double>());
}

// The default attributes of an entity (attributes.json, the numbers as the bits of a double), read when first asked for.
const std::map<std::string, double>* attributeDefaults(const std::filesystem::path& data, const std::string& entity) {
    static std::map<std::string, std::map<std::string, double>> kept;
    if (const auto it = kept.find(entity); it != kept.end()) return it->second.empty() ? nullptr : &it->second;
    std::map<std::string, double>& out = kept[entity];
    std::ifstream in(data / "attributes.json", std::ios::binary);
    const std::string wanted = "minecraft:" + entity;
    const json doc = json::parse(in, [&](int depth, json::parse_event_t event, json& parsed) {  // (only that entity's: the whole table is a few MB as a tree)
        return !(depth == 2 && event == json::parse_event_t::key && parsed != wanted) && !(depth == 1 && event == json::parse_event_t::key && parsed == "attributes");
    }, false);
    if (doc.is_object() && doc.contains("entities") && doc["entities"].contains(wanted)) {
        for (const auto& [id, bits] : doc["entities"][wanted].items()) {
            const std::uint64_t raw = std::strtoull(bits.get<std::string>().c_str(), nullptr, 16);
            double v = 0.0;
            std::memcpy(&v, &raw, sizeof v);
            out[stripNamespace(id)] = v;
        }
    }
    return out.empty() ? nullptr : &out;
}

}  // namespace

// ---- who a command is about ----

std::string CommandRunner::nameOf(int mob) {
    if (mob == 0) return s.services_.playerName;
    if (const ItemEntity* e = itemOf(mob)) return e->marker ? tr("entity.minecraft.marker") : itemDisplayName(e->stack, s.services_.language);
    const Mob* m = s.mobSim_ ? s.mobSim_->find(mob) : nullptr;
    if (m == nullptr) return "Server";
    return m->customName.empty() ? tr("entity.minecraft." + std::string(m->species->id)) : m->customName;
}

std::optional<CommandRunner::Found> CommandRunner::oneEntity(const std::string& text, bool items) {
    const SelectorPtr selRead = selector(text);
    const Selector& sel = *selRead;
    if (!selectorOptionsKnown(sel)) return std::nullopt;
    const std::vector<Found> found = entities(sel, items);
    if (found.size() != 1) {
        fail(tr(found.empty() ? "argument.entity.notfound.entity" : "argument.entity.toomany"));
        return std::nullopt;
    }
    return found[0];
}

// Whether a tag of the game's data ("entity_type", "skeletons") holds an id, tags within tags followed. Each tag asked for is kept.
bool CommandRunner::inTag(const std::string& registry, const std::string& tag, const std::string& id) {
    static std::map<std::string, std::set<std::string>> kept;
    static std::uint64_t of = 0;
    if (of != datapacks::revision()) kept.clear(), of = datapacks::revision();
    const std::string key = registry + "/" + full(tag);
    if (kept.count(key) == 0) {
        std::set<std::string>& ids = kept[key];
        std::set<std::string> been;
        const std::function<void(const std::string&)> read = [&](const std::string& name) {
            if (!been.insert(name).second) return;
            const std::size_t colon = name.find(':');
            const json doc = readJsonFile(s.dataRoot_ / "data" / name.substr(0, colon) / "tags" / registry / (name.substr(colon + 1) + ".json"));
            if (!doc.is_object()) return;
            for (const json& v : doc.value("values", json::array())) {
                const std::string e = v.is_string() ? v.get<std::string>() : v.is_object() ? v.value("id", std::string()) : std::string();
                if (!e.empty() && e[0] == '#') read(full(e.substr(1)));
                else ids.insert(stripNamespace(e));
            }
        };
        read(full(tag));
    }
    return kept[key].count(stripNamespace(id)) != 0;
}

// ---- data packs and their functions ----

DataPacks& CommandRunner::packs(GameSession& s) {
    if (!s.packsRead_) {
        s.packsRead_ = true;
        s.packs_.read(s.savePath_.parent_path() / "datapacks", s.cmd_.packsOff, s.cmd_.packOrder);
        s.registryNames_.clear();
        s.commandCache_.reset();
    }
    return s.packs_;
}

// Runs a function's lines from `from`. False when it cannot be run at all (`error` says why); `out` holds what its /return gave.
bool CommandRunner::call(GameSession& s, const std::string& id, const NbtTag* arguments, const Source& from, int depth, Frame& out, int& ran, std::string& error) {
    const DataPacks::Lines found = packs(s).function(id);
    if (found == nullptr) {
        error = fill(s.services_.language.get("arguments.function.unknown"), {id});
        return false;
    }
    const std::vector<std::string>& lines = *found;
    std::vector<std::string> filled;
    if (std::any_of(lines.begin(), lines.end(), [](const std::string& l) { return l[0] == '$'; })) {
        for (const std::string& line : lines) {
            std::string missing;
            const auto text = line[0] == '$' ? fillMacro(line, arguments != nullptr ? *arguments : NbtTag::compound(), missing) : std::optional<std::string>(line);
            if (!text) {
                error = fill(s.services_.language.get("commands.function.instantiationFailure"), {id, fill(s.services_.language.get("commands.function.error.missing_argument"), {id, missing})});
                return false;
            }
            filled.push_back(*text);
        }
    }
    const int most = std::max(1, std::atoi(s.gameRuleValue("max_command_sequence_length").c_str()));
    out = Frame{};
    out.depth = depth;
    for (const std::string& line : filled.empty() ? lines : filled) {
        if (++s.commandsRun_ > most || depth > maxFunctionDepth()) break;
        ++ran;
        perform(s, line, &from, nullptr, nullptr, &out);
        if (s.trace_) *s.trace_ << std::string(static_cast<std::size_t>(depth) * 4, ' ') << "[C] " << line << "\n";
        if (out.done) break;
    }
    return true;
}

void CommandRunner::functionCommand() {
    const std::string name = full(arg("name"));
    const std::vector<std::string> list = packs(s).named(name);
    if (list.empty()) return fail(name[0] == '#' ? tr("arguments.function.tag.unknown", {name.substr(1)}) : tr("arguments.function.unknown", {name}));
    std::optional<NbtTag> macro;
    if (find("arguments") != nullptr) {
        macro = parseSnbt(arg("arguments"));
        if (!macro) return fail("Invalid NBT");
    } else if (has("with")) {
        const auto target = dataTarget(has("block") ? "block" : has("entity") ? "entity" : "storage", arg("source"));
        if (!target) return;
        NbtTag room;
        if (find("path") != nullptr) {
            const auto path = NbtPath::parse(arg("path"));
            if (!path) return fail(tr("arguments.nbtpath.node.invalid"));
            const std::vector<NbtTag*> at = path->get(lookAt(*target, room, &*path));
            if (at.size() != 1) return fail(at.empty() ? tr("arguments.nbtpath.nothing_found", {path->text()}) : tr("commands.data.get.multiple"));
            macro = *at[0];
        } else macro = lookAt(*target, room);
        if (macro->type != NbtTag::Type::Compound) return fail(tr("commands.function.error.argument_not_compound", {toSnbt(*macro)}));
    }
    int ran = 0, sum = 0;
    bool returned = false;
    const bool tracing = command == "debug";
    if (tracing && frame != nullptr) return fail(tr("commands.debug.function.noRecursion"));
    std::string traceName;
    std::ofstream trace;
    if (tracing) {
        const std::filesystem::path dir = s.services_.gameDir / "debug";
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        traceName = "debug-trace-" + std::to_string(s.gameTime_) + ".txt";
        trace.open(dir / traceName);
        if (!trace) return fail(tr("commands.debug.function.traceFailed"));
        s.trace_ = &trace;
    }
    for (const std::string& id : list) {
        Frame out;
        std::string error;
        if (tracing) trace << id << "\n";
        const bool went = call(s, id, macro ? &*macro : nullptr, src, frame != nullptr ? frame->depth + 1 : 1, out, ran, error);
        if (!went) {
            s.trace_ = nullptr;
            return fail(error);
        }
        if (out.done) returned = true, sum += out.value, failed = failed || !out.ok;
    }
    s.trace_ = nullptr;
    result = returned ? sum : ran;
    if (tracing) {
        result = ran;
        return say(list.size() == 1 ? tr("commands.debug.function.success.single", {std::to_string(ran), list[0], traceName})
                                    : tr("commands.debug.function.success.multiple", {std::to_string(ran), std::to_string(list.size()), traceName}));
    }
    if (failed) return;
    if (list.size() > 1) return say(returned ? tr("commands.function.success.multiple.result", {std::to_string(list.size())}) : tr("commands.function.success.multiple", {std::to_string(ran), std::to_string(list.size())}));
    say(returned ? tr("commands.function.success.single.result", {std::to_string(sum), list[0]}) : tr("commands.function.success.single", {std::to_string(ran), list[0]}));
}

// ReturnCommand: ends the function it stands in with a value, or with a failure.
void CommandRunner::returnCommand(const CommandParse& parse, const std::string& text) {
    Frame out;
    for (const CommandPart& part : parse.parts) {
        if (!part.node->redirectsToRoot) continue;
        int value = 0;
        bool ok = false;
        perform(s, text.substr(std::min(text.size(), part.end + 1)), &src, &value, &ok, frame);  // return run <command>: its result
        out.value = value, out.ok = ok;
        break;
    }
    if (has("fail")) out.ok = false;
    else if (find("value") != nullptr) out.value = std::atoi(arg("value").c_str());
    result = out.value;
    failed = !out.ok;
    if (frame != nullptr) frame->done = true, frame->ok = out.ok, frame->value = out.value;
}

void CommandRunner::scheduleCommand() {
    const std::string name = full(arg("function"));
    auto& list = s.cmd_.scheduled;
    if (has("clear")) {
        const std::size_t gone = std::erase_if(list, [&](const CommandState::Scheduled& e) { return e.name == name; });
        if (gone == 0) return fail(tr("commands.schedule.cleared.failure", {name}));
        result = static_cast<int>(gone);
        return say(tr("commands.schedule.cleared.success", {std::to_string(gone), name}));
    }
    if (packs(s).named(name).empty()) return fail(name[0] == '#' ? tr("arguments.function.tag.unknown", {name.substr(1)}) : tr("arguments.function.unknown", {name}));
    const std::int64_t in = ticksOf(arg("time"));
    if (in <= 0) return fail(tr("commands.schedule.same_tick"));
    if (const auto lines = packs(s).function(name); lines != nullptr && std::any_of(lines->begin(), lines->end(), [](const std::string& l) { return l[0] == '$'; })) return fail(tr("commands.schedule.macro"));
    if (!has("append")) std::erase_if(list, [&](const CommandState::Scheduled& e) { return e.name == name; });
    list.push_back({name, s.gameTime_ + in});
    result = static_cast<int>((s.gameTime_ + in) % 2147483647);
    say(tr(name[0] == '#' ? "commands.schedule.created.tag" : "commands.schedule.created.function", {name, std::to_string(in), std::to_string(s.gameTime_ + in)}));
}

void CommandRunner::datapackCommand() {
    DataPacks& all = packs(s);
    CommandState& c = s.cmd_;
    const auto shown = [&](const std::string& pack) {
        const std::string about = pack == "vanilla" ? "built-in" : "world";
        return std::string(kSection) + (c.packsOff.count(pack) == 0 ? "a" : "c") + "[" + pack + " (" + about + ")]" + kSection + "r";
    };
    // ponytail: the game's three experiments (minecart_improvements, redstone_experiments, trade_rebalance) are not offered here: Create World has them, and only the trades are built.
    if (has("list")) {
        std::vector<std::string> on = {shown("vanilla")}, off;
        for (const std::string& p : all.found()) (c.packsOff.count(p) == 0 ? on : off).push_back(shown(p));
        result = 0;
        if (!has("available")) result += static_cast<int>(on.size()), say(tr("commands.datapack.list.enabled.success", {std::to_string(on.size()), joined(on)}));
        if (!has("enabled")) {
            result += static_cast<int>(off.size());
            say(off.empty() ? tr("commands.datapack.list.available.none") : tr("commands.datapack.list.available.success", {std::to_string(off.size()), joined(off)}));
        }
        return;
    }
    const auto plain = [](std::string v) { return v.size() >= 2 && v.front() == '"' && v.back() == '"' ? v.substr(1, v.size() - 2) : v; };
    if (has("create")) {
        const std::string name = plain(arg("id"));
        if (name.empty() || !std::all_of(name.begin(), name.end(), [](unsigned char ch) { return std::isalnum(ch) || ch == '_' || ch == '-' || ch == '.' || ch == ' '; }) || name.find("..") != std::string::npos)
            return fail(tr("commands.datapack.create.invalid_name", {name}));
        const std::filesystem::path dir = s.savePath_.parent_path() / "datapacks" / name;
        std::error_code ec;
        if (std::filesystem::exists(dir, ec)) return fail(tr("commands.datapack.create.already_exists", {name}));
        std::filesystem::create_directories(dir / "data" / "minecraft", ec);
        json about = json::parse(arg("description"), nullptr, false);
        if (about.is_discarded()) about = plain(arg("description"));
        std::ofstream out(dir / "pack.mcmeta", std::ios::binary);
        out << json{{"pack", {{"description", about}, {"min_format", 1}, {"max_format", 999}}}}.dump(2);
        if (!out) return fail(tr("commands.datapack.create.io_failure", {name}));
        c.packsOff.insert("file/" + name);
        s.packsRead_ = false;
        return say(tr("commands.datapack.create.success", {name}));
    }
    std::string name = plain(arg("name"));
    const auto known = [&](const std::string& p) { return p == "vanilla" || std::find(all.found().begin(), all.found().end(), p) != all.found().end(); };
    if (!known(name)) return fail(tr("commands.datapack.unknown", {name}));
    if (has("disable")) {
        if (c.packsOff.count(name) != 0) return fail(tr("commands.datapack.disable.failed", {name}));
        if (name == "vanilla") return fail(tr("commands.datapack.disable.failed.feature", {name}));
        say(tr("commands.datapack.modify.disable", {shown(name)}));
        c.packsOff.insert(name);
    } else {
        if (c.packsOff.count(name) == 0) return fail(tr("commands.datapack.enable.failed", {name}));
        std::vector<std::string> order = all.found();
        std::erase(order, name);
        auto at = has("first") ? order.begin() : order.end();
        if (find("existing") != nullptr) {
            const std::string other = plain(arg("existing"));
            if (!known(other)) return fail(tr("commands.datapack.unknown", {other}));
            at = std::find(order.begin(), order.end(), other);
            if (at == order.end()) at = order.begin();
            else if (has("after")) ++at;
        }
        order.insert(at, name);
        c.packOrder = std::move(order);
        c.packsOff.erase(name);
        say(tr("commands.datapack.modify.enable", {shown(name)}));
    }
    s.packsStale_ = true;
}

// What the data packs do by themselves, once a tick: #load after they were read, the functions whose time has come, #tick.
void GameSession::tickCommands() {
    if (remote_ || !commands_) return;
    if (packsStale_) packsStale_ = packsRead_ = loadedPacks_ = false;
    commandsRun_ = 0;
    std::erase_if(markers_, [](const ItemEntity& m) { return m.gone(); });
    CommandRunner::Source server;
    server.mob = kServer;
    const std::array<double, 3> spawn = worldSpawn();
    server.x = spawn[0], server.y = spawn[1], server.z = spawn[2];
    const auto run = [&](const std::string& name) {
        for (const std::string& id : CommandRunner::packs(*this).named(name)) {
            CommandRunner::Frame out;
            int ran = 0;
            std::string error;
            if (!CommandRunner::call(*this, id, nullptr, server, 1, out, ran, error)) falcon::log::line("function %s: %s\n", id.c_str(), error.c_str());
        }
    };
    if (!loadedPacks_) {
        loadedPacks_ = true;
        const std::filesystem::path world = savePath_.parent_path();
        for (const std::string& note : worldPackNotes(world, worldDataPacks(world))) {
            falcon::log::line("%s\n", note.c_str());
            addChatMessage(note);
        }
        run("#minecraft:load");
        packsTick_ = !CommandRunner::packs(*this).named("#minecraft:tick").empty();
    }
    if (packsTick_) run("#minecraft:tick");
    if (cmd_.scheduled.empty()) return;
    std::vector<std::string> due;
    std::erase_if(cmd_.scheduled, [&](const CommandState::Scheduled& e) {
        if (e.at > gameTime_) return false;
        due.push_back(e.name);
        return true;
    });
    for (const std::string& name : due) run(name);
}

// ---- advancements and recipes ----

void CommandRunner::advancementCommand() {
    if (!picksPlayer(arg("targets"))) return;
    if (!s.advancementTree_) return unsupported("/advancement");
    const AdvancementTree& tree = *s.advancementTree_;
    const auto& all = tree.all();
    const bool grant = has("grant");
    const std::string verb = grant ? "commands.advancement.grant." : "commands.advancement.revoke.", who = s.services_.playerName;
    const auto title = [&](const AdvancementDef& d) { return "[" + (d.title.empty() ? tr(d.titleKey()) : d.title) + "]"; };
    std::vector<int> picked;
    int at = -1;
    if (has("everything")) {
        for (std::size_t i = 0; i < all.size(); ++i) picked.push_back(static_cast<int>(i));
    } else {
        at = tree.indexOf(stripNamespace(arg("advancement")));
        if (at < 0) return fail(tr("argument.resource.not_found", {full(arg("advancement")), "minecraft:advancement"}));  // (ponytail: the ones that only unlock recipes are not kept: /recipe)
        if (has("until") || has("through")) {
            for (int p = tree.indexOf(all[static_cast<std::size_t>(at)].parent); p >= 0; p = tree.indexOf(all[static_cast<std::size_t>(p)].parent)) picked.insert(picked.begin(), p);
        }
        picked.push_back(at);
        if (has("from") || has("through")) {
            for (std::size_t i = picked.size() - 1; i < picked.size(); ++i) {
                for (const int child : all[static_cast<std::size_t>(picked[i])].children) picked.push_back(child);
            }
        }
    }
    const auto forget = [&](const AdvancementDef& d) {
        bool had = s.advancements_.erase(d.id) != 0;
        for (const auto& [name, criterion] : d.criteria) had = s.advancements_.erase(d.id + "#" + name) != 0 || had;
        return had;
    };
    if (find("criterion") != nullptr) {
        const AdvancementDef& d = all[static_cast<std::size_t>(at)];
        const std::string criterion = arg("criterion"), key = d.id + "#" + criterion;
        if (d.criteria.count(criterion) == 0) return fail(tr("commands.advancement.criterionNotFound", {title(d), criterion}));
        const auto met = [&](const std::string& c) { return s.advancements_.count(d.id) != 0 || s.advancements_.count(d.id + "#" + c) != 0; };
        if (met(criterion) == grant) return fail(tr(verb + "criterion.to.one.failure", {criterion, title(d), who}));
        if (grant) {
            s.advancements_.insert(key);
            if (std::all_of(d.requirements.begin(), d.requirements.end(), [&](const auto& any) { return std::any_of(any.begin(), any.end(), met); })) (void)s.grantAdvancement(d.id);
        } else {
            const bool whole = s.advancements_.erase(d.id) != 0;  // (done: the other criteria stay met)
            for (const auto& [name, c] : d.criteria) {
                if (whole && name != criterion) s.advancements_.insert(d.id + "#" + name);
            }
            s.advancements_.erase(key);
        }
        s.awaitedAt_ = static_cast<std::size_t>(-1);
        return say(tr(verb + "criterion.to.one.success", {criterion, title(d), who}));
    }
    int changed = 0;
    for (const int i : picked) {
        const AdvancementDef& d = all[static_cast<std::size_t>(i)];
        changed += grant ? (s.grantAdvancement(d.id) ? 1 : 0) : (forget(d) ? 1 : 0);
    }
    s.awaitedAt_ = static_cast<std::size_t>(-1);
    const std::string what = picked.size() == 1 ? title(all[static_cast<std::size_t>(picked[0])]) : std::to_string(picked.size());
    const std::string key = verb + (picked.size() == 1 ? "one" : "many") + ".to.one.";
    if (changed == 0) return fail(tr(key + "failure", {what, who}));
    result = changed;
    say(tr(key + "success", {what, who}));
}

void CommandRunner::recipeCommand() {
    if (!picksPlayer(arg("targets"))) return;
    const std::vector<std::string>& known = s.commandContext().names("minecraft:recipe");
    std::vector<std::string> wanted;
    if (find("recipe") == nullptr) wanted = known;
    else {
        const std::string id = full(arg("recipe"));
        if (std::find(known.begin(), known.end(), id) == known.end()) return fail(tr("argument.resource.not_found", {id, "minecraft:recipe"}));
        wanted.push_back(id);
    }
    int changed = 0;
    std::vector<Item> fresh;
    for (const std::string& id : wanted) {
        const std::string name = stripNamespace(id);
        if (has("give") ? s.recipes_.insert(name).second : s.recipes_.erase(name) != 0) {
            ++changed;
            if (const auto item = has("give") && fresh.size() < 8 ? itemRegistry().find(name) : std::nullopt) fresh.push_back(*item);
        }
    }
    if (!fresh.empty()) s.recipeToast_.add(fresh);
    if (changed == 0) return fail(tr(has("give") ? "commands.recipe.give.failed" : "commands.recipe.take.failed"));
    result = changed;
    say(tr(has("give") ? "commands.recipe.give.success.single" : "commands.recipe.take.success.single", {std::to_string(changed), s.services_.playerName}));
}

// ---- attributes ----

// What the player's changed attributes add, for AttributeBonuses; a mob's go where its walk, its blow and its health read them.
// ponytail: a mob's movement_speed, attack_damage and max_health work; its other attributes only keep the value. A mob's changes are not saved.
void GameSession::attributesChanged(int mob) {
    const AttributeChanges& changes = cmd_.attributes[mob];
    const std::map<std::string, double>* usual = attributeDefaults(dataRoot_, mob == 0 ? "player" : mobSim_ && mobSim_->find(mob) ? mobSim_->find(mob)->species->id : "");
    const auto base = [&](const std::string& id) {
        const auto it = usual != nullptr ? usual->find(id) : std::map<std::string, double>::const_iterator{};
        return usual != nullptr && it != usual->end() ? it->second : 0.0;
    };
    if (mob == 0) {
        for (std::size_t a = 0; a < static_cast<std::size_t>(Attribute::Count); ++a) {
            const auto it = changes.find(attributeName(static_cast<Attribute>(a)));
            double add = 0.0, share = 0.0, total = 1.0;
            if (it != changes.end()) {
                if (it->second.base) add += *it->second.base - base(it->first);
                for (const auto& [id, m] : it->second.modifiers) {
                    if (m.operation == 0) add += m.amount;
                    else if (m.operation == 1) share += m.amount;
                    else total *= 1.0 + m.amount;
                }
            }
            equipment_.change(static_cast<Attribute>(a), add, share, total);
        }
        refreshMaxHealth();
        return;
    }
    Mob* m = mobSim_ ? mobSim_->find(mob) : nullptr;
    if (m == nullptr) return;
    const auto now = [&](const char* id) {
        const auto it = changes.find(id);
        return it == changes.end() ? base(id) : it->second.apply(base(id), base(id));
    };
    if (const double speed = base("movement_speed"); speed > 0.0) m->speedScale = static_cast<float>(std::max(0.0, now("movement_speed") / speed));
    m->attackBonus = static_cast<float>(now("attack_damage") - base("attack_damage"));
    if (changes.count("max_health") != 0) {
        m->maxHealth = static_cast<float>(std::clamp(now("max_health"), 1.0, 1024.0));
        m->health = std::min(m->health, m->maxHealth);
    }
}

void CommandRunner::attributeCommand() {
    const auto who = oneEntity(arg("target"));
    if (!who) return;
    const std::string id = stripNamespace(arg("attribute")), name = tr("attribute.name." + id), whose = nameOf(who->mob);
    const Mob* m = who->mob != 0 && s.mobSim_ ? s.mobSim_->find(who->mob) : nullptr;
    const std::map<std::string, double>* usual = attributeDefaults(s.dataRoot_, m != nullptr ? m->species->id : "player");
    if (usual == nullptr) return fail(tr("commands.attribute.failed.entity", {whose}));
    const auto at = usual->find(id);
    if (at == usual->end()) return fail(tr("commands.attribute.failed.no_attribute", {whose, name}));
    double base = at->second;
    if (m != nullptr && id == "max_health" && m->maxHealth > 0.0f && s.cmd_.attributes[who->mob].count(id) == 0) base = m->maxHealth;  // (a horse's own)
    AttributeChange& change = s.cmd_.attributes[who->mob][id];
    const double scale = find("scale") != nullptr ? std::atof(arg("scale").c_str()) : 1.0;
    const auto found = [&](const char* key, double v, std::vector<std::string> values) {
        result = static_cast<int>(v * scale);
        values.push_back(number(v));
        say(tr(key, values));
    };
    if (has("modifier")) {
        const std::string modifier = full(arg("id"));
        const auto it = change.modifiers.find(modifier);
        if (has("add")) {
            if (it != change.modifiers.end()) return fail(tr("commands.attribute.failed.modifier_already_present", {modifier, name, whose}));
            change.modifiers[modifier] = {std::atof(arg("value").c_str()), has("add_multiplied_base") ? 1 : has("add_multiplied_total") ? 2 : 0};
            s.attributesChanged(who->mob);
            return say(tr("commands.attribute.modifier.add.success", {modifier, name, whose}));
        }
        if (it == change.modifiers.end()) return fail(tr("commands.attribute.failed.no_modifier", {name, whose, modifier}));
        if (has("get")) return found("commands.attribute.modifier.value.get.success", it->second.amount, {modifier, name, whose});
        change.modifiers.erase(it);
        s.attributesChanged(who->mob);
        return say(tr("commands.attribute.modifier.remove.success", {modifier, name, whose}));
    }
    if (has("base")) {
        if (has("get")) return found("commands.attribute.base_value.get.success", change.base.value_or(base), {name, whose});
        if (has("set")) change.base = std::atof(arg("value").c_str());
        else change.base.reset();
        s.attributesChanged(who->mob);
        return say(tr(has("set") ? "commands.attribute.base_value.set.success" : "commands.attribute.base_value.reset.success", {name, whose, number(change.base.value_or(base))}));
    }
    double value = change.apply(base, base);
    if (m == nullptr) {  // (with what is worn and held)
        for (std::size_t a = 0; a < static_cast<std::size_t>(Attribute::Count); ++a) {
            if (id == attributeName(static_cast<Attribute>(a))) value = s.equipment().apply(static_cast<Attribute>(a), base);
        }
        if (id == "movement_speed") value = s.player_.attributes.movementSpeed;  // (and Speed or Slowness)
        if (id == "max_health") value = s.vitals_.maxHealth;
    }
    found("commands.attribute.value.get.success", value, {name, whose});
}

// ---- predicates and number providers ----

// A JSON argument: a file's id ("minecraft:block/fast_cooking"), or the thing itself in SNBT.
std::shared_ptr<const json> CommandRunner::dataArgument(const char* kind, const std::string& text) {
    if (!text.empty() && (text[0] == '{' || text[0] == '[' || text[0] == '-' || text[0] == '.' || std::isdigit(static_cast<unsigned char>(text[0])))) {
        const auto tag = parseSnbt(text);
        return tag ? std::make_shared<const json>(nbtToJson(*tag)) : nullptr;
    }
    if (text.find("..") != std::string::npos) return nullptr;
    const std::string id = full(text);
    const std::size_t colon = id.find(':');
    const DataPacks& all = packs(s);  // (first: it empties the cache when it reads them anew)
    return CommandCache::of(CommandCache::of(s).data, std::string(kind) + "/" + id, [&]() -> std::shared_ptr<const json> {
        const auto own = all.file(kind, id);
        json doc = own ? json::parse(*own, nullptr, false) : readJsonFile(s.dataRoot_ / "data" / id.substr(0, colon) / kind / (id.substr(colon + 1) + ".json"));
        return doc.is_discarded() ? nullptr : std::make_shared<const json>(std::move(doc));
    });
}

bool CommandRunner::placeMatches(const json& predicate, double x, double y, double z) {
    const int bx = fl(x), by = fl(y), bz = fl(z);
    for (const auto& [raw, value] : predicate.items()) {
        const std::string key = stripNamespace(raw);
        const auto any = [&](const auto& matches) { return value.is_array() ? std::any_of(value.begin(), value.end(), matches) : matches(value); };
        if (key == "position") {
            if ((value.contains("x") && !within(value["x"], x)) || (value.contains("y") && !within(value["y"], y)) || (value.contains("z") && !within(value["z"], z))) return false;
        } else if (key == "biomes") {
            const std::string here(s.biomeNameAt(bx, by, bz));
            if (!any([&](const json& b) { return b.is_string() && (b.get<std::string>().starts_with('#') ? s.biomeInTag(here, b.get<std::string>().substr(1)) : bareId(b) == stripNamespace(here)); })) return false;
        } else if (key == "dimension") {
            if (s.dimensionIndex(bareId(value)) != s.dimension_) return false;
        } else if (key == "block") {
            const Block here = s.renderer_.level().block(bx, by, bz);
            const json blocks = value.value("blocks", json());
            const auto is = [&](const json& b) { return b.is_string() && matches(here, b.get<std::string>()); };
            if (!blocks.is_null() && !(blocks.is_array() ? std::any_of(blocks.begin(), blocks.end(), is) : is(blocks))) return false;
            const json states = value.value("state", json::object());  // (named: a range-for lets go of what a temporary's items() walk over)
            for (const auto& [name, wanted] : states.items()) {
                if (!wanted.is_string() || s.registry_->get(here, name) != wanted.get<std::string>()) return false;
            }
        } else if (key == "structures") {
            const WorldPipeline* pipeline = s.dims_[static_cast<std::size_t>(s.dimension_)].pipeline.get();
            if (pipeline == nullptr) return false;
            const auto in = pipeline->structuresAt(bx, by, bz);
            if (!any([&](const json& w) { return std::any_of(in.begin(), in.end(), [&](const auto& e) { return e.second && stripNamespace(e.first) == bareId(w); }); })) return false;
        } else if (key == "smokey") {
            if (value.is_boolean() && s.smokeUnder(bx, by, bz) != value.get<bool>()) return false;
        } else if (key == "can_see_sky") {
            bool sky = true;
            for (int y1 = by + 1; y1 < kMaxY && sky; ++y1) sky = !s.registry_->state(s.renderer_.level().block(bx, y1, bz)).has(kStateOpaqueCube);
            if (value.is_boolean() && sky != value.get<bool>()) return false;
        } else {
            return false;  // (light, fluid: not looked at, so never met)
        }
    }
    return true;
}

// EntityPredicate over what Falcon knows of the player and its mobs; a part it does not know is never met.
bool CommandRunner::entityMatches(const json& predicate, int mob) {
    const Mob* m = mob != 0 && s.mobSim_ ? s.mobSim_->find(mob) : nullptr;
    if (mob != 0 && m == nullptr) return false;
    const double x = m ? m->x : s.player_.x, y = m ? m->y : s.player_.y, z = m ? m->z : s.player_.z;
    const std::string type = m ? m->species->id : "player";
    const auto effect = [&](const std::string& id) { return m ? m->effects.find(id) : s.effects_.find(id); };
    for (const auto& [raw, value] : predicate.items()) {
        const std::string key = stripNamespace(raw);
        if (key == "type" || key == "entity_type") {
            const auto is = [&](const json& t) { return t.is_string() && typeIs(t.get<std::string>(), type); };
            if (!(value.is_array() ? std::any_of(value.begin(), value.end(), is) : is(value))) return false;
        } else if (key == "distance") {
            const double dx = x - src.x, dy = y - src.y, dz = z - src.z;
            if ((value.contains("absolute") && !within(value["absolute"], std::sqrt(dx * dx + dy * dy + dz * dz))) || (value.contains("horizontal") && !within(value["horizontal"], std::hypot(dx, dz))) ||
                (value.contains("x") && !within(value["x"], std::fabs(dx))) || (value.contains("y") && !within(value["y"], std::fabs(dy))) || (value.contains("z") && !within(value["z"], std::fabs(dz)))) return false;
        } else if (key == "location") {
            if (!placeMatches(value, x, y, z)) return false;
        } else if (key == "stepping_on") {
            if (!placeMatches(value, x, y - 0.2, z)) return false;
        } else if (key == "flags") {
            for (const auto& [flag, wanted] : value.items()) {
                bool is = false;
                if (flag == "is_on_ground") is = m ? m->onGround : s.player_.onGround;
                else if (flag == "is_on_fire") is = m ? m->burn > 0 : s.burnTicks_ > 0;
                else if (flag == "is_sneaking") is = !m && s.player_.sneaking;
                else if (flag == "is_sprinting") is = !m && s.player_.sprinting;
                else if (flag == "is_swimming") is = !m && s.player_.isSwimming();
                else if (flag == "is_flying") is = !m && s.player_.flying;
                else if (flag == "is_baby") is = m != nullptr && m->growth < 0;
                else return false;
                if (!wanted.is_boolean() || is != wanted.get<bool>()) return false;
            }
        } else if (key == "effects") {
            for (const auto& [id, wanted] : value.items()) {
                const StatusEffect* e = effect(stripNamespace(id));
                if (e == nullptr || (wanted.contains("amplifier") && !within(wanted["amplifier"], e->amplifier)) || (wanted.contains("duration") && !within(wanted["duration"], e->duration))) return false;
            }
        } else if (key == "nbt") {
            const auto pattern = value.is_string() ? parseSnbt(value.get<std::string>()) : std::nullopt;
            if (!pattern || !nbtMatches(*pattern, entityNbt(m == nullptr, m, &*pattern))) return false;
        } else if (key == "team") {
            const Team* t = s.scoreboard_.teamOf(m ? mobHolder(*m) : s.services_.playerName);
            if (t == nullptr || !value.is_string() || t->name != value.get<std::string>()) return false;
        } else if (key == "vehicle" || key == "passenger") {
            int other = m ? (key == "vehicle" ? m->vehicle : m->passenger) : key == "vehicle" ? s.mount_ : 0;
            if (m && key == "passenger" && s.mount_ == m->id) return entityMatches(value, 0);
            const bool behind = m && key == "passenger" && m->passenger2 != 0 && entityMatches(value, m->passenger2);
            if (!behind && (other == 0 || !entityMatches(value, other))) return false;
        } else if (key == "equipment") {
            for (const auto& [slot, wanted] : value.items()) {
                static const std::map<std::string, int> kPlayer = {{"head", Inventory::kHead}, {"chest", Inventory::kChest}, {"legs", Inventory::kLegs}, {"feet", Inventory::kFeet}, {"offhand", Inventory::kOffhand}};
                static const std::map<std::string, std::size_t> kMob = {{"head", 0}, {"chest", 1}, {"legs", 2}, {"feet", 3}, {"mainhand", 4}, {"offhand", 5}};
                std::string have;
                if (!m) have = slot == "mainhand" ? s.inventory_.selectedItem().type().name : kPlayer.count(slot) != 0 && !s.inventory_.item(kPlayer.at(slot)).isEmpty() ? s.inventory_.item(kPlayer.at(slot)).type().name : "";
                else have = kMob.count(slot) != 0 ? gearName(*m, kMob.at(slot)) : "";
                const json items = wanted.value("items", json());
                const auto is = [&](const json& i) { return !have.empty() && bareId(i) == have; };
                if (!(items.is_array() ? std::any_of(items.begin(), items.end(), is) : is(items))) return false;
            }
        } else if (key == "type_specific/player" && !m) {
            if (value.contains("level") && !within(value["level"], s.vitals_.level)) return false;
            if (value.contains("gamemode")) {
                static const char* const kModes[4] = {"survival", "creative", "adventure", "spectator"};
                const auto is = [&](const json& g) { return g == kModes[std::clamp(s.info_.gameType, 0, 3)]; };
                const json& g = value["gamemode"];
                if (!(g.is_array() ? std::any_of(g.begin(), g.end(), is) : is(g))) return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

// A loot predicate asked by a command (/execute if predicate, @e[predicate=...]): about `mob` (0 the player) at the source's place.
bool CommandRunner::predicateMet(const json& p, int mob, int depth) {
    if (depth > 16) return false;
    if (p.is_array()) return std::all_of(p.begin(), p.end(), [&](const json& t) { return predicateMet(t, mob, depth + 1); });
    if (p.is_string()) {
        const auto named = dataArgument("predicate", p.get<std::string>());
        return named && predicateMet(*named, mob, depth + 1);
    }
    if (!p.is_object()) return false;
    const std::string type = bareId(p.contains("type") ? p["type"] : p.value("condition", json()));
    const auto term = [&](const json& t) { return predicateMet(t, mob, depth + 1); };
    const json terms = p.value("terms", json::array());
    if (type == "all_of") return std::all_of(terms.begin(), terms.end(), term);
    if (type == "any_of") return std::any_of(terms.begin(), terms.end(), term);
    if (type == "inverted") return p.contains("term") && !term(p["term"]);
    if (type == "random_chance") return s.randomFloat() < static_cast<float>(providerValue(p.value("chance", json(0)), false).value_or(0.0));
    if (type == "weather_check") {
        const bool rain = s.weather_.rain(1.0) > 0.2f, thunder = s.weather_.thunder(1.0) > 0.9f;
        return (!p.contains("raining") || p["raining"] == rain) && (!p.contains("thundering") || p["thundering"] == thunder);
    }
    if (type == "time_check") {
        const std::int64_t period = p.value("period", std::int64_t{0});
        return within(p.value("value", json()), static_cast<double>(period > 0 ? s.dayTime_ % period : s.dayTime_));
    }
    if (type == "int_value_check" || type == "float_value_check" || type == "value_check") {
        const auto v = providerValue(p.value("value", json(0)), type != "float_value_check");
        return v && within(p.value("range", json()), *v);
    }
    if (type == "location_check") {
        const json where = p.value("predicate", json::object());
        return placeMatches(where, src.x + p.value("offsetX", 0), src.y + p.value("offsetY", 0), src.z + p.value("offsetZ", 0));
    }
    if (type == "match_block") return placeMatches(json{{"block", p}}, src.x, src.y, src.z);
    if (type == "entity_scores") {
        const Mob* m = mob != 0 && s.mobSim_ ? s.mobSim_->find(mob) : nullptr;
        const json scores = p.value("scores", json::object());
        for (const auto& [objective, range] : scores.items()) {
            const auto v = s.scoreboard_.score(m ? mobHolder(*m) : s.services_.playerName, objective);
            if (!v || !within(range, *v)) return false;
        }
        return true;
    }
    if (type == "entity_properties") return p.value("entity", std::string("this")) == "this" && entityMatches(p.value("predicate", json::object()), mob);
    return false;
}

std::optional<double> CommandRunner::providerValue(const json& provider, bool integer) {
    ProviderContext context;
    context.condition = [&](const json& c) { return predicateMet(c, src.mob); };
    context.named = [&](const std::string& id) {
        auto named = dataArgument(integer ? "context_int_provider" : "context_float_provider", id);
        if (!named) named = dataArgument(integer ? "context_float_provider" : "context_int_provider", id);
        return named ? std::optional<json>(*named) : std::nullopt;
    };
    context.random = [&] { return static_cast<double>(s.randomFloat()); };
    context.other = [&](const json& p) -> std::optional<double> {
        const std::string type = bareId(p.value("type", json()));
        if (type == "score") {
            const json target = p.value("target", json());
            std::string holder = target.is_object() ? target.value("name", std::string()) : std::string();
            if (holder.empty()) {
                const Mob* m = src.mob != 0 && s.mobSim_ ? s.mobSim_->find(src.mob) : nullptr;
                const ItemEntity* const e = itemOf(src.mob);
                holder = m ? mobHolder(*m) : e != nullptr ? itemHolder(*e) : s.services_.playerName;
            }
            const auto v = s.scoreboard_.score(holder, p.value("score", std::string()));
            return static_cast<double>(v.value_or(0)) * p.value("scale", 1.0);
        }
        if (type == "storage") {
            NbtTag room;
            const auto path = NbtPath::parse(p.value("path", std::string()));
            const std::vector<NbtTag*> at = path ? path->get(lookAt({'s', 0, {}, full(p.value("storage", std::string())), {}}, room)) : std::vector<NbtTag*>{};
            return at.size() == 1 && at[0]->isNumber() ? nbtNumber(*at[0]) : 0.0;
        }
        return std::nullopt;
    };
    return computeValue(provider, integer, context, providerError);
}

void CommandRunner::computeCommand() {
    if (find("computePos") != nullptr) {
        const Pos p = position(arg("computePos"), true);
        if (!p.ok) return;
        src.x = p.x + 0.5, src.y = p.y, src.z = p.z + 0.5;
    } else if (find("computeTarget") != nullptr) {
        const auto who = oneEntity(arg("computeTarget"));
        if (!who) return;
        src.mob = who->mob, src.x = who->x, src.y = who->y, src.z = who->z;
    }
    const bool integer = has("integer");
    const auto provider = dataArgument(integer ? "context_int_provider" : "context_float_provider", arg("provider"));
    if (!provider) return fail(tr("argument.resource_or_id.no_such_element", {full(arg("provider")), integer ? "minecraft:context_int_provider" : "minecraft:context_float_provider"}));
    const auto v = providerValue(*provider, integer);
    if (!v) return fail(providerError);
    result = static_cast<int>(std::floor(*v * (find("scale") != nullptr ? std::atof(arg("scale").c_str()) : 1.0)));
    const bool named = arg("provider")[0] != '{' && !std::isdigit(static_cast<unsigned char>(arg("provider")[0]));
    std::vector<std::string> words = {integer ? std::to_string(static_cast<long long>(*v)) : number(*v)};
    if (named) words.insert(words.begin(), full(arg("provider")));
    const bool exact = static_cast<double>(result) == *v;
    if (!exact) words.push_back(std::to_string(result));
    say(tr(std::string("command.compute.result.") + (named ? "named." : "unnamed.") + (exact ? "exact" : "rounded"), words));
}

// ---- the clock ----

void CommandRunner::tickCommand() {
    CommandState& c = s.cmd_;
    if (has("query")) {
        std::vector<float> ms = c.tickMillis;
        std::sort(ms.begin(), ms.end());
        double sum = 0.0;
        for (const float v : ms) sum += v;
        const auto at = [&](double share) { return ms.empty() ? std::string("0.0") : fixed(ms[static_cast<std::size_t>(static_cast<double>(ms.size() - 1) * share)], 1); };
        const std::string average = fixed(ms.empty() ? 0.0 : sum / static_cast<double>(ms.size()), 1), rate = fixed(c.tickRate, 1), target = fixed(1000.0 / c.tickRate, 1);
        result = static_cast<int>(c.tickRate);
        if (c.sprint > 0) {
            say(tr("commands.tick.status.sprinting"));
            say(tr("commands.tick.query.rate.sprinting", {rate, average}));
        } else {
            say(tr(c.frozen ? "commands.tick.status.frozen" : !ms.empty() && sum / static_cast<double>(ms.size()) > 1000.0 / c.tickRate ? "commands.tick.status.lagging" : "commands.tick.status.running"));
            say(tr("commands.tick.query.rate.running", {rate, average, target}));
        }
        return say(tr("commands.tick.query.percentiles", {at(0.5), at(0.95), at(0.99), std::to_string(ms.size())}));
    }
    if (has("rate")) {
        c.tickRate = std::clamp(static_cast<float>(std::atof(arg("rate").c_str())), 1.0f, 10000.0f);
        result = static_cast<int>(c.tickRate);
        return say(tr("commands.tick.rate.success", {fixed(c.tickRate, 1)}));
    }
    if (has("freeze") || has("unfreeze")) {
        c.frozen = has("freeze");
        c.steps = 0;
        if (c.frozen) c.sprint = 0;
        result = c.frozen ? 1 : 0;
        return say(tr(c.frozen ? "commands.tick.status.frozen" : "commands.tick.status.running"));
    }
    if (has("step")) {
        if (has("stop")) {
            if (c.steps <= 0) return fail(tr("commands.tick.step.stop.fail"));
            c.steps = 0;
            return say(tr("commands.tick.step.stop.success"));
        }
        if (!c.frozen) return fail(tr("commands.tick.step.fail"));
        c.steps = static_cast<int>(find("time") != nullptr ? ticksOf(arg("time")) : 1);
        return say(tr("commands.tick.step.success", {std::to_string(c.steps)}));
    }
    if (has("stop")) {  // sprint stop
        if (c.sprint <= 0) return fail(tr("commands.tick.sprint.stop.fail"));
        s.endSprint();
        return say(tr("commands.tick.sprint.stop.success"));
    }
    c.sprint = ticksOf(arg("time"));
    c.sprinted = 0, c.sprintSeconds = 0.0;
    say(tr("commands.tick.status.sprinting"));
}

void GameSession::endSprint() {
    const double ticks = static_cast<double>(std::max<std::int64_t>(1, cmd_.sprinted)), seconds = std::max(cmd_.sprintSeconds, 0.001);
    cmd_.sprint = 0;
    addChatMessage(fill(services_.language.get("commands.tick.sprint.report"), {std::to_string(static_cast<long long>(ticks / seconds)), fixed(seconds * 1000.0 / ticks, 2)}));
}

void CommandRunner::debugCommand() {
    if (has("function")) return functionCommand();
    CommandState& c = s.cmd_;
    if (has("start")) {
        if (c.profiling) return fail(tr("commands.debug.alreadyRunning"));
        c.profiling = true, c.profiledFrom = s.gameTime_, c.profileClock = clockNow();
        return say(tr("commands.debug.started"));
    }
    if (!c.profiling) return fail(tr("commands.debug.notRunning"));
    c.profiling = false;
    const double seconds = std::max(0.001, clockNow() - c.profileClock);
    const std::int64_t ticks = s.gameTime_ - c.profiledFrom;
    result = static_cast<int>(static_cast<double>(ticks) / seconds);
    say(tr("commands.debug.stopped", {fixed(seconds, 2), std::to_string(ticks), fixed(static_cast<double>(ticks) / seconds, 2)}));
}

void CommandRunner::stopwatchCommand() {
    auto& all = s.cmd_.stopwatches;
    const std::string id = full(arg("id"));
    const double now = s.stopwatchClock();
    if (has("create")) {
        if (!all.emplace(id, -now).second) return fail(tr("commands.stopwatch.already_exists", {id}));
        return say(tr("commands.stopwatch.create.success", {id}));
    }
    const auto it = all.find(id);
    if (it == all.end()) return fail(tr("commands.stopwatch.does_not_exist", {id}));
    if (has("query")) {
        const double seconds = it->second + now;
        result = static_cast<int>(seconds * (find("scale") != nullptr ? std::atof(arg("scale").c_str()) : 1.0));
        return say(tr("commands.stopwatch.query", {id, fixed(seconds, 3)}));
    }
    if (has("restart")) {
        it->second = -now;
        return say(tr("commands.stopwatch.restart.success", {id}));
    }
    all.erase(it);
    say(tr("commands.stopwatch.remove.success", {id}));
}

double GameSession::stopwatchClock() {
    if (openedAt_ == 0.0) openedAt_ = clockNow();
    return cmd_.stopwatchClock = clockNow() - openedAt_;
}

// ---- chunks and biomes ----

// ponytail: the chunks are marked and saved, but one farther away than the render distance is not loaded, so nothing goes on in it (the Wii has no room for more).
void CommandRunner::forceloadCommand() {
    static const char* const kDims[3] = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
    const std::string dim = kDims[std::clamp(s.dimension_, 0, 2)];
    auto& forced = s.cmd_.forced[static_cast<std::size_t>(std::clamp(s.dimension_, 0, 2))];
    const auto text = [](int x, int z) { return "[" + std::to_string(x) + ", " + std::to_string(z) + "]"; };
    const auto column = [&](const char* name) {
        const std::string v = arg(name);
        const std::size_t space = v.find(' ');
        const Pos p = position(v.substr(0, space) + " ~ " + (space == std::string::npos ? "~" : v.substr(space + 1)), true);
        return std::pair<int, int>{chunkOf(static_cast<int>(p.x)), chunkOf(static_cast<int>(p.z))};
    };
    if (has("query")) {
        if (find("pos") != nullptr) {
            const auto at = column("pos");
            if (forced.count(at) == 0) return fail(tr("commands.forceload.query.failure", {text(at.first, at.second), dim}));
            return say(tr("commands.forceload.query.success", {text(at.first, at.second), dim}));
        }
        if (forced.empty()) return fail(tr("commands.forceload.added.none", {dim}));
        std::vector<std::string> names;
        for (const auto& [x, z] : forced) names.push_back(text(x, z));
        result = static_cast<int>(names.size());
        return say(names.size() == 1 ? tr("commands.forceload.list.single", {dim, names[0]}) : tr("commands.forceload.list.multiple", {std::to_string(names.size()), dim, joined(names)}));
    }
    if (has("all")) {
        forced.clear();
        return say(tr("commands.forceload.removed.all", {dim}));
    }
    const auto a = column("from"), b = find("to") != nullptr ? column("to") : a;
    const int x0 = std::min(a.first, b.first), x1 = std::max(a.first, b.first), z0 = std::min(a.second, b.second), z1 = std::max(a.second, b.second);
    const long long count = static_cast<long long>(x1 - x0 + 1) * (z1 - z0 + 1);
    if (count > 256) return fail(tr("commands.forceload.toobig", {"256", std::to_string(count)}));
    int changed = 0;
    for (int x = x0; x <= x1; ++x) {
        for (int z = z0; z <= z1; ++z) changed += has("add") ? (forced.insert({x, z}).second ? 1 : 0) : static_cast<int>(forced.erase({x, z}));
    }
    const std::string key = has("add") ? "commands.forceload.added." : "commands.forceload.removed.";
    if (changed == 0) return fail(tr(key + "failure"));
    result = changed;
    say(changed == 1 ? tr(key + "single", {text(x0, z0), dim}) : tr(key + "multiple", {std::to_string(changed), dim, text(x0, z0), text(x1, z1)}));
}

void CommandRunner::fillBiomeCommand() {
    const Pos a = position(arg("from"), true), b = position(arg("to"), true);
    if (!a.ok || !b.ok) return;
    const worldgen::OverworldGenerator* generator = s.activeGenerator();
    if (generator == nullptr) return unsupported("/fillbiome");
    const std::string name = full(arg("biome"));
    const worldgen::BiomeId biome = generator->biomes().find(name);
    if (biome == worldgen::kNoBiome) return fail(tr("argument.resource.not_found", {name, "minecraft:worldgen/biome"}));
    // (FillBiomeCommand: whole cells of 4 x 4 x 4)
    const auto cell = [](double v) { return static_cast<int>(std::floor(v / 4.0)); };
    const int x0 = cell(std::min(a.x, b.x)), x1 = cell(std::max(a.x, b.x)), y0 = std::max(cell(std::min(a.y, b.y)), kMinY / 4), y1 = std::min(cell(std::max(a.y, b.y)), kMaxY / 4 - 1), z0 = cell(std::min(a.z, b.z)), z1 = cell(std::max(a.z, b.z));
    const long long volume = 64LL * (x1 - x0 + 1) * (y1 - y0 + 1) * (z1 - z0 + 1), most = std::atoll(s.gameRuleValue("max_block_modifications").c_str());
    if (volume > most) return fail(tr("commands.fillbiome.toobig", {std::to_string(most), std::to_string(volume)}));
    for (int cx = x0 >> 2; cx <= x1 >> 2; ++cx) {
        for (int cz = z0 >> 2; cz <= z1 >> 2; ++cz) {
            if (!s.renderer_.level().isLoaded(cx * 16, cz * 16)) return fail(tr("argument.pos.unloaded"));
        }
    }
    const std::string filter = arg("filter");
    WorldEdits& edits = *s.dims_[static_cast<std::size_t>(s.dimension_)].edits;
    int changed = 0;
    std::set<std::pair<int, int>> chunks;
    for (int x = x0; x <= x1; ++x) {
        for (int z = z0; z <= z1; ++z) {
            for (int y = y0; y <= y1; ++y) {
                const std::string here(s.biomeNameAt(x * 4 + 2, y * 4 + 2, z * 4 + 2));
                if (here == name) continue;
                if (!filter.empty() && !(filter[0] == '#' ? s.biomeInTag(here, filter.substr(1)) : full(filter) == here)) continue;
                edits.setBiome(x, y, z, static_cast<std::uint8_t>(biome));
                chunks.insert({x >> 2, z >> 2});
                ++changed;
            }
        }
    }
    if (changed == 0) return fail(tr("commands.fillbiome.no_changes"));
    for (const auto& [cx, cz] : chunks) s.renderer_.refreshBiomes({cx, cz});  // (the grass, leaves and water take the new colours)
    s.renderer_.reloadChunks();
    s.biomeHereAt_ = {0, 1 << 30, 0, 0};  // (what the player stands in is asked again)
    result = changed;
    say(tr("commands.fillbiome.success.count", {std::to_string(changed), std::to_string(x0 * 4), std::to_string(y0 * 4), std::to_string(z0 * 4), std::to_string(x1 * 4 + 3), std::to_string(y1 * 4 + 3), std::to_string(z1 * 4 + 3)}));
}

// ---- entities ----

void CommandRunner::moveEntity(int mob, double x, double y, double z, std::optional<float> yaw, std::optional<float> pitch) {
    if (mob == 0) {
        s.player_.setPosition(x, y, z);
        s.player_.vx = s.player_.vy = s.player_.vz = 0.0;
        s.player_.fallDistance = 0.0;
        if (yaw) s.player_.yaw = *yaw;
        if (pitch) s.player_.pitch = std::clamp(*pitch, -90.0f, 90.0f);
        s.holdForLoading();
        return;
    }
    if (ItemEntity* e = itemOf(mob)) {
        e->x = e->xo = x, e->y = e->yo = y, e->z = e->zo = z;
        if (yaw) e->yaw = *yaw;
        if (pitch && e->marker) e->pitch = *pitch;
        return;
    }
    Mob* m = s.mobSim_ ? s.mobSim_->find(mob) : nullptr;
    if (m == nullptr) return;
    m->x = m->xo = x, m->y = m->yo = y, m->z = m->zo = z;
    m->vx = m->vy = m->vz = 0.0;
    m->path.clear();
    if (yaw) m->yaw = m->yawo = *yaw;
    if (pitch) m->headPitch = *pitch;
}

void CommandRunner::spreadPlayersCommand() {
    const SelectorPtr selRead = selector(arg("targets"));
    const Selector& sel = *selRead;
    if (!selectorOptionsKnown(sel)) return;
    const std::vector<Found> who = entities(sel);
    if (who.empty()) return fail(tr("argument.entity.notfound.entity"));
    const std::string center = arg("center");
    const std::size_t space = center.find(' ');
    const Pos c = position(center.substr(0, space) + " ~ " + (space == std::string::npos ? "~" : center.substr(space + 1)), false);
    if (!c.ok) return;
    const double apart = std::atof(arg("spreadDistance").c_str()), range = std::atof(arg("maxRange").c_str());
    const int top = find("maxHeight") != nullptr ? std::atoi(arg("maxHeight").c_str()) : kMaxY;
    if (top < kMinY) return fail(tr("commands.spreadplayers.failed.invalid.height", {std::to_string(top), std::to_string(kMinY)}));
    // One place for each entity, or for each team (those without one share a place).
    const bool teams = arg("respectTeams") == "true";
    std::map<std::string, std::size_t> group;
    std::vector<std::size_t> placeOf;
    for (const Found& e : who) {
        const Mob* m = e.mob != 0 && s.mobSim_ ? s.mobSim_->find(e.mob) : nullptr;
        const Team* t = teams ? s.scoreboard_.teamOf(m ? mobHolder(*m) : s.services_.playerName) : nullptr;
        placeOf.push_back(teams ? group.emplace(t != nullptr ? t->name : std::string(), group.size()).first->second : placeOf.size());
    }
    const std::size_t count = teams ? group.size() : who.size();
    const auto random = [&](double lo, double hi) { return lo + static_cast<double>(s.randomFloat()) * (hi - lo); };
    const Level& level = s.renderer_.level();
    // The block a head would be over: down from the top through two free cells to something solid; nullopt over liquid or fire.
    const auto ground = [&](double x, double z) -> std::optional<int> {
        const int bx = fl(x), bz = fl(z);
        if (!level.isLoaded(bx, bz)) return std::nullopt;
        for (int y = std::min(top, kMaxY - 1); y > kMinY; --y) {
            const Block b = level.block(bx, y, bz);
            if (s.registry_->isAir(b)) continue;
            const std::string& name = s.registry_->type(b).name;
            if (s.registry_->state(b).has(kStateLiquid) || name.ends_with("fire")) return std::nullopt;
            return y + 1;
        }
        return std::nullopt;
    };
    std::vector<std::array<double, 2>> spots(count);
    for (auto& p : spots) p = {random(c.x - range, c.x + range), random(c.z - range, c.z + range)};
    bool good = false;
    double nearest = 0.0;
    for (int tries = 0; tries < 10000 && !good; ++tries) {  // (pushed off each other until all keep their distance, then moved off what they cannot stand on)
        good = true;
        nearest = 1e30;
        for (std::size_t i = 0; i < count; ++i) {
            double px = 0.0, pz = 0.0;
            for (std::size_t j = 0; j < count; ++j) {
                if (i == j) continue;
                const double dx = spots[i][0] - spots[j][0], dz = spots[i][1] - spots[j][1], d = std::hypot(dx, dz);
                nearest = std::min(nearest, d);
                if (d < apart) px += d > 1e-6 ? dx / d : random(-1.0, 1.0), pz += d > 1e-6 ? dz / d : random(-1.0, 1.0);
            }
            if (px != 0.0 || pz != 0.0) {
                good = false;
                const double l = std::max(1e-6, std::hypot(px, pz));
                spots[i][0] += px / l, spots[i][1] += pz / l;
            }
            const double x = std::clamp(spots[i][0], c.x - range, c.x + range), z = std::clamp(spots[i][1], c.z - range, c.z + range);
            if (x != spots[i][0] || z != spots[i][1]) good = false, spots[i] = {x, z};
        }
        if (good) {
            for (auto& p : spots) {
                if (!ground(p[0], p[1])) good = false, p = {random(c.x - range, c.x + range), random(c.z - range, c.z + range)};
            }
        }
    }
    const std::string cx = fixed(c.x, 2), cz = fixed(c.z, 2), n = std::to_string(count), kind = teams ? "teams" : "entities";
    if (!good) return fail(tr("commands.spreadplayers.failed." + kind, {n, cx, cz, fixed(nearest > 1e29 ? 0.0 : nearest, 2)}));
    for (std::size_t i = 0; i < who.size(); ++i) {
        const auto& p = spots[placeOf[i]];
        moveEntity(who[i].mob, std::floor(p[0]) + 0.5, *ground(p[0], p[1]), std::floor(p[1]) + 0.5, std::nullopt, std::nullopt);
    }
    double sum = 0.0;
    for (std::size_t i = 0; i < count; ++i) {
        double best = count > 1 ? 1e30 : 0.0;
        for (std::size_t j = 0; j < count; ++j) {
            if (i != j) best = std::min(best, std::hypot(spots[i][0] - spots[j][0], spots[i][1] - spots[j][1]));
        }
        sum += best;
    }
    result = static_cast<int>(count);
    say(tr("commands.spreadplayers.success." + kind, {n, cx, cz, fixed(sum / static_cast<double>(count), 2)}));
}

// ponytail: the animation and its length are not looked at; a mob swings in the ways its model has.
void CommandRunner::swingCommand() {
    std::vector<int> who;
    if (find("targets") == nullptr) who.push_back(src.mob);
    else {
        const SelectorPtr selRead = selector(arg("targets"));
        const Selector& sel = *selRead;
        if (!selectorOptionsKnown(sel)) return;
        for (const Found& e : entities(sel)) who.push_back(e.mob);
        if (who.empty()) return fail(tr("argument.entity.notfound.entity"));
    }
    int swung = 0;
    std::string last;
    for (const int id : who) {
        if (id == 0) s.hand_.swing(has("offhand"));
        else if (Mob* m = s.mobSim_ ? s.mobSim_->find(id) : nullptr; m != nullptr && !m->boat && !m->cartItems) m->attackCooldown = std::max(m->attackCooldown, 19);
        else continue;
        ++swung;
        last = nameOf(id);
    }
    if (swung == 0) return fail(tr("commands.swing.failed.notliving"));
    result = swung;
    say(swung == 1 ? tr("commands.swing.success.single", {last}) : tr("commands.swing.success.multiple", {std::to_string(swung)}));
}

void CommandRunner::spectateCommand() {
    if (find("player") != nullptr && !picksPlayer(arg("player"))) return;
    if (s.info_.gameType != 3) return fail(tr("commands.spectate.not_spectator", {s.services_.playerName}));
    if (find("target") == nullptr) {
        s.camera_ = 0;
        return say(tr("commands.spectate.success.stopped"));
    }
    const auto who = oneEntity(arg("target"));
    if (!who) return;
    if (who->mob == 0) return fail(tr("commands.spectate.self"));
    s.camera_ = who->mob;
    say(tr("commands.spectate.success.started", {nameOf(who->mob)}));
}

// ---- the rest ----

// ponytail: only the player's own profile is known: another name or id would have to be asked of the account service.
void CommandRunner::fetchProfileCommand() {
    const NbtTag me = entityNbt(true, nullptr);
    const NbtTag* uuid = me.get("UUID");
    const std::string id = uuid != nullptr ? toSnbt(*uuid) : std::string();
    const std::string profile = "{name: \"" + s.services_.playerName + "\"" + (id.empty() ? "" : ", id: " + id) + "}";
    if (has("entity")) {
        const auto who = oneEntity(arg("entity"));
        if (!who) return;
        if (who->mob != 0) return fail(tr("commands.fetchprofile.no_profile", {nameOf(who->mob)}));
        return say(tr("commands.fetchprofile.entity.success", {s.services_.playerName, profile}));
    }
    if (has("id")) return fail(tr("commands.fetchprofile.id.failure", {arg("id")}));
    if (lowerCase(arg("name")) != lowerCase(s.services_.playerName)) return fail(tr("commands.fetchprofile.name.failure", {arg("name")}));
    say(tr("commands.fetchprofile.name.success", {arg("name"), profile}));
}

void CommandRunner::postEffectCommand() {
    auto& on = s.cmd_.postEffects;
    const std::string who = s.services_.playerName, id = full(arg("posteffect"));
    if (!picksPlayer(has("list") ? arg("target") : arg("targets"))) return;
    if (has("list")) {
        if (on.empty()) return say(tr("commands.posteffect.list.empty", {who}));
        result = static_cast<int>(on.size());
        return say(tr("commands.posteffect.list.success", {who, std::to_string(on.size()), joined({on.begin(), on.end()})}));
    }
    if (has("clear")) {
        if (on.empty()) return fail(tr("commands.posteffect.clear.failed"));
        on.clear();
        return say(tr("commands.posteffect.clear.success.single", {who}));
    }
    if (has("add")) {
        if (!on.insert(id).second) return fail(tr("commands.posteffect.add.failed"));
        return say(tr("commands.posteffect.add.success.single", {id, who}));
    }
    if (on.erase(id) == 0) return fail(tr("commands.posteffect.remove.failed"));
    say(tr("commands.posteffect.remove.success.single", {id, who}));
}

void CommandRunner::versionCommand() {
    say(tr("commands.version.header"));
    int data = 0;
    if (std::ifstream in(s.dataRoot_ / "attributes.json", std::ios::binary); in) {  // {"data_version": N, ...: read off the front, the file is large
        std::string head(256, '\0');
        in.read(head.data(), static_cast<std::streamsize>(head.size()));
        if (const std::size_t at = head.find("\"data_version\""); at != std::string::npos) data = std::atoi(head.c_str() + head.find(':', at) + 1);
    }
    say(tr("commands.version.id", {kCurrentVersionName}));
    say(tr("commands.version.name", {kCurrentVersionName}));
    say(tr("commands.version.data", {std::to_string(data)}));
    say(tr("commands.version.series", {"main"}));
    say(tr("commands.version.protocol", {"779", "0x30b"}));
    say(tr("commands.version.stable.yes"));
}

// ponytail: the bar shows other players only, so a waypoint's colour and style are only kept. In a world for one the player is the only one that sends a waypoint.
void CommandRunner::waypointCommand() {
    static const char* const kDims[3] = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
    if (has("list")) return say(tr("commands.waypoint.list.success", {"1", kDims[std::clamp(s.dimension_, 0, 2)], s.services_.playerName}));
    const auto who = oneEntity(arg("waypoint"));
    if (!who) return;
    CommandState& c = s.cmd_;
    if (has("style")) {
        if (who->mob == 0) c.waypointStyle = has("reset") ? std::string() : full(arg("style"));
        return say(tr("commands.waypoint.modify.style"));
    }
    if (has("reset")) {
        if (who->mob == 0) c.waypointColor.clear();
        return say(tr("commands.waypoint.modify.color.reset"));
    }
    if (who->mob == 0) c.waypointColor = arg("color");
    say(tr("commands.waypoint.modify.color", {arg("color")}));
}

void CommandRunner::dialogCommand() {
    if (!picksPlayer(arg("targets"))) return;
    if (has("clear")) {
        s.dialog_.reset();
        s.dialogClosed_ = true;
        return say(tr("commands.dialog.clear.single", {s.services_.playerName}));
    }
    auto dialog = dataArgument("dialog", arg("dialog"));
    if (!dialog || !dialog->is_object()) return fail(tr("argument.resource_or_id.no_such_element", {full(arg("dialog")), "minecraft:dialog"}));
    s.dialog_ = std::move(dialog);
    say(tr("commands.dialog.show.single", {s.services_.playerName}));
}

json CommandRunner::resolved(const json& c, int depth) {
    if (depth > 16) return json("");
    if (c.is_array()) {
        json out = json::array();
        for (const json& part : c) out.push_back(resolved(part, depth + 1));
        return out;
    }
    if (!c.is_object()) return c;
    json out = c;  // (its style stays)
    const auto text = [&](const char* key) { return c.contains(key) && c[key].is_string() ? c[key].get<std::string>() : std::string(); };
    json parts = json::array();
    if (const std::string key = text("translate"); !key.empty()) {
        std::string line = s.services_.language.get(key);
        if (line == key && !text("fallback").empty()) line = text("fallback");
        const json none = json::array();
        const json& with = c.contains("with") && c["with"].is_array() ? c["with"] : none;
        std::size_t next = 0;
        std::string piece;
        for (std::size_t i = 0; i < line.size(); ++i) {  // %s in order, %1$s by number, %% a percent sign
            if (line[i] != '%' || i + 1 >= line.size()) {
                piece += line[i];
                continue;
            }
            std::size_t j = i + 1, index = next;
            if (line[j] == '%') {
                piece += '%', i = j;
                continue;
            }
            while (j < line.size() && std::isdigit(static_cast<unsigned char>(line[j]))) ++j;
            if (j > i + 1 && j + 1 < line.size() && line[j] == '$') index = static_cast<std::size_t>(std::max(1, std::atoi(line.c_str() + i + 1)) - 1), ++j;
            else j = i + 1, ++next;
            if (j >= line.size() || line[j] != 's') {
                piece += line[i];
                continue;
            }
            parts.push_back(piece);
            piece.clear();
            if (index < with.size()) parts.push_back(resolved(with[index], depth + 1));
            i = j;
        }
        parts.push_back(piece);
        out.erase("translate");
    } else if (c.contains("score") && c["score"].is_object()) {
        const std::string name = c["score"].value("name", std::string()), objective = c["score"].value("objective", std::string());
        for (const Holder& h : name == "*" ? std::vector<Holder>{{s.services_.playerName, ""}} : holders(name)) {
            if (const auto v = s.scoreboard_.score(h.name, objective)) parts.push_back(std::to_string(*v));
            break;
        }
    } else if (const std::string who = text("selector"); !who.empty()) {
        std::string names;
        for (const Found& e : entities(*selector(who))) names += (names.empty() ? "" : ", ") + nameOf(e.mob);
        parts.push_back(names);
    } else if (const std::string where = text("nbt"); !where.empty()) {
        const char* kind = c.contains("storage") ? "storage" : c.contains("block") ? "block" : "entity";
        const auto target = dataTarget(kind, text(kind));
        const auto path = NbtPath::parse(where);
        if (target && path) {
            NbtTag room;
            std::string all;
            for (const NbtTag* found : path->get(lookAt(*target, room, &*path))) all += (all.empty() ? "" : ", ") + (found->type == NbtTag::Type::String ? found->text : toSnbt(*found));
            const json inner = c.value("interpret", false) ? json::parse(all, nullptr, false) : json();
            parts.push_back(inner.is_discarded() || inner.is_null() ? json(all) : resolved(inner, depth + 1));
        }
    } else if (const std::string key = text("keybind"); !key.empty()) parts.push_back(s.services_.language.get(key));  // ponytail: the action's name, not the key it is on
    if (c.contains("extra") && c["extra"].is_array()) {
        for (const json& part : c["extra"]) parts.push_back(resolved(part, depth + 1));
    }
    if (!parts.empty()) out["extra"] = std::move(parts);
    if (!out.contains("text")) out["text"] = "";
    return out;
}

std::string CommandRunner::component(const std::string& raw) {
    const json parsed = json::parse(raw, nullptr, false);
    if (parsed.is_discarded()) {  // (the 1.21.5+ way of writing one: SNBT)
        const auto tag = parseSnbt(raw);
        return tag && (tag->type == NbtTag::Type::Compound || tag->type == NbtTag::Type::List) ? s.componentText(nbtToJson(*tag)) : raw;
    }
    return s.componentText(parsed);
}

std::string GameSession::componentText(const json& component) {
    CommandRunner runner{*this, {}, {}, {}};
    return legacyText(parseChatComponent(runner.resolved(component)));
}

// The dialogs a dialog_list shows: ids, a list of them or a #tag.
std::vector<std::string> GameSession::dialogsNamed(const std::string& idOrTag) {
    if (idOrTag.empty() || idOrTag[0] != '#') return {full(idOrTag)};
    if (remote_) return remote_->dialogTag(full(idOrTag.substr(1)));
    std::vector<std::string> out;
    std::string path = full(idOrTag.substr(1));
    std::istringstream in = datapacks::open(dataRoot_ / "data" / path.substr(0, path.find(':')) / "tags" / "dialog" / (path.substr(path.find(':') + 1) + ".json"));
    const json tag = json::parse(in, nullptr, false);
    if (!tag.is_object() || !tag.contains("values")) return out;
    for (const json& v : tag["values"]) {
        if (v.is_string()) for (std::string& id : dialogsNamed(v.get<std::string>())) out.push_back(std::move(id));
    }
    return out;
}

// A dialog by its id, for one that leads to another.
std::shared_ptr<const json> GameSession::dialogNamed(const std::string& id) {
    if (remote_) {  // (the server's own)
        const NbtTag* dialog = remote_->dialog(full(id));
        return dialog != nullptr ? std::make_shared<const json>(dialogJson(*dialog)) : nullptr;
    }
    CommandRunner runner{*this, {}, {}, {}};
    auto dialog = runner.dataArgument("dialog", id);
    return dialog && dialog->is_object() ? dialog : nullptr;
}

json GameSession::serverLinkButtons() const {
    json out = json::array();
    if (!remote_) return out;
    for (const net::ServerLink& link : remote_->links()) {
        out.push_back({{"label", link.key.empty() ? nbtToJson(link.label) : json{{"translate", link.key}}}, {"action", {{"type", "open_url"}, {"url", link.url}}}});
    }
    return out;
}

// PauseScreen's own button and Minecraft.openQuickActions: one dialog of the tag is shown itself, more of them as a list; without any, the pause menu has the server's links.
std::shared_ptr<const json> GameSession::dialogForMenu(const std::string& tag) {
    const std::vector<std::string> ids = dialogsNamed("#" + tag);
    if (ids.size() == 1) return dialogNamed(ids.front());
    if (ids.size() > 1) return std::make_shared<const json>(json{{"type", "dialog_list"}, {"title", {{"translate", tag == "pause_screen_additions" ? "menu.custom_options.title" : "menu.quick_actions.title"}}}, {"external_title", {{"translate", "menu.custom_options"}}}, {"dialogs", "#" + tag}, {"exit_action", {{"label", {{"translate", "gui.back"}}}}}});
    if (tag != "pause_screen_additions" || !remote_ || remote_->links().empty()) return nullptr;
    return std::make_shared<const json>(json{{"type", "server_links"}, {"title", {{"translate", "menu.server_links.title"}}}, {"external_title", {{"translate", "menu.server_links"}}}, {"exit_action", {{"label", {{"translate", "gui.back"}}}}}});
}

// More commands, by name; false when it is none of them.
bool CommandRunner::runMore() {
    static const std::map<std::string, void (CommandRunner::*)()> kMore = {
        {"advancement", &CommandRunner::advancementCommand}, {"attribute", &CommandRunner::attributeCommand}, {"compute", &CommandRunner::computeCommand},
        {"datapack", &CommandRunner::datapackCommand}, {"debug", &CommandRunner::debugCommand}, {"dialog", &CommandRunner::dialogCommand},
        {"fetchprofile", &CommandRunner::fetchProfileCommand}, {"fillbiome", &CommandRunner::fillBiomeCommand}, {"forceload", &CommandRunner::forceloadCommand},
        {"function", &CommandRunner::functionCommand}, {"posteffect", &CommandRunner::postEffectCommand}, {"recipe", &CommandRunner::recipeCommand},
        {"schedule", &CommandRunner::scheduleCommand}, {"spectate", &CommandRunner::spectateCommand}, {"spreadplayers", &CommandRunner::spreadPlayersCommand},
        {"stopwatch", &CommandRunner::stopwatchCommand}, {"swing", &CommandRunner::swingCommand}, {"tick", &CommandRunner::tickCommand},
        {"version", &CommandRunner::versionCommand}, {"waypoint", &CommandRunner::waypointCommand}};
    if (command == "reload") {
        s.packsStale_ = true;
        say(tr("commands.reload.success"));
        return true;
    }
    const auto it = kMore.find(command);
    if (it == kMore.end()) return false;
    if (elsewhere() && (command == "fillbiome" || command == "forceload" || command == "spreadplayers")) {
        fail(tr("argument.pos.unloaded"));
        return true;
    }
    (this->*it->second)();
    return true;
}

}  // namespace falcon
