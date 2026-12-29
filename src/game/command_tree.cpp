#include "falcon/game/command_tree.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <set>
#include <map>
#include <cctype>
#include <cstdlib>
#include <fstream>

namespace falcon {

namespace {

using json = nlohmann::json;

// The names the rest of this file knows (26.3's), from 26.4's.
void readArgument(const json& a, CommandNode& node) {
    std::string type = a.value("type", std::string());
    const std::string bare = type.substr(type.find(':') + 1);
    if (bare == "integer" || bare == "float" || bare == "double" || bare == "bool") type = "brigadier:" + bare;
    if (bare == "word" || bare == "quoted_string" || bare == "greedy_string") {
        type = "brigadier:string";
        node.properties["type"] = bare == "word" ? "word" : bare == "quoted_string" ? "phrase" : "greedy";
    }
    if (bare == "entity") {
        node.properties["type"] = a.value("players_only", false) ? "players" : "entities";
        node.properties["amount"] = a.value("single_result", false) ? "single" : "multiple";
    }
    if (bare == "score_holder") node.properties["amount"] = a.value("multiple", false) ? "multiple" : "single";
    node.parser = type;
}

std::unique_ptr<CommandNode> readNode(const std::string& name, const json& j, bool inheritRestricted) {
    auto node = std::make_unique<CommandNode>();
    node->name = name;
    const std::string type = j.value("type", std::string("literal"));
    node->kind = type == "argument" ? CommandNode::Kind::Argument : type == "root" ? CommandNode::Kind::Root : CommandNode::Kind::Literal;
    node->parser = j.value("parser", std::string());
    node->executable = j.value("executable", false);
    // 26.4 writes "argument": {"type": "ns:integer", "min": 0} where 26.3 had "parser" and "properties", and renamed some of both.
    const auto argument = j.find("argument");
    const bool newLayout = argument != j.end() && argument->is_object();
    if (newLayout) readArgument(*argument, *node);
    if (const auto props = newLayout ? argument : j.find("properties"); props != j.end() && props->is_object()) {
        for (const auto& [key, value] : props->items()) {
            if (newLayout && key == "type") continue;
            if (value.is_string()) node->properties[key] = value.get<std::string>();
            else if (value.is_boolean()) node->properties[key] = value.get<bool>() ? "true" : "false";
            else if (value.is_number_integer()) node->properties[key] = std::to_string(value.get<long long>());
            else if (value.is_number()) node->properties[key] = std::to_string(value.get<double>());
        }
    }
    if (const auto redirect = j.find("redirect"); redirect != j.end() && redirect->is_array()) {
        for (const json& step : *redirect) {
            if (step.is_string()) node->redirect.push_back(step.get<std::string>());
        }
    }
    // "permissions": {"type": "ns:require", "permission": {"type": "ns:command_level", "level": "gamemasters"}}: what only a game master may run.
    bool restricted = inheritRestricted;
    if (const auto permissions = j.find("permissions"); permissions != j.end() && permissions->is_object()) {
        const std::string text = permissions->dump();
        restricted = restricted || text.find("command_level") != std::string::npos;
    }
    node->restricted = restricted;
    if (const auto children = j.find("children"); children != j.end() && children->is_object()) {
        for (const auto& [childName, child] : children->items()) node->children.push_back(readNode(childName, child, restricted));
    }
    return node;
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// SharedSuggestionProvider.matchesSubStr: the typed text starts the whole name, or starts the name after a separator ("pick" finds "iron_pickaxe").
bool matchesSubStr(const std::string& partialLower, const std::string& candidate) {
    const std::string c = lower(candidate);
    for (std::size_t i = 0; i < c.size(); ++i) {
        if (i != 0 && c[i - 1] != '.' && c[i - 1] != '_' && c[i - 1] != '/' && c[i - 1] != ':') continue;
        if (c.compare(i, partialLower.size(), partialLower) == 0) return true;
    }
    return partialLower.empty();
}

struct ArgResult {
    bool ok = false;
    bool incomplete = false;  // the text ended before the argument did
    std::size_t end = 0;
    std::string error;
};

std::size_t wordEnd(const std::string& t, std::size_t pos) {
    const std::size_t e = t.find(' ', pos);
    return e == std::string::npos ? t.size() : e;
}

// Past the matching close of a [...] or {...} group that starts at `pos` (nested groups and quoted text are skipped); npos if it is not closed.
std::size_t groupEnd(const std::string& t, std::size_t pos) {
    int depth = 0;
    char quote = 0;
    for (std::size_t i = pos; i < t.size(); ++i) {
        const char c = t[i];
        if (quote != 0) {
            if (c == '\\') ++i;
            else if (c == quote) quote = 0;
            continue;
        }
        if (c == '"' || c == '\'') quote = c;
        else if (c == '[' || c == '{') ++depth;
        else if (c == ']' || c == '}') {
            if (--depth == 0) return i + 1;
        }
    }
    return std::string::npos;
}

bool parseNumber(const std::string& s, bool integer, double& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    out = std::strtod(s.c_str(), &end);
    if (end == nullptr || *end != '\0') return false;
    if (integer && s.find_first_of(".eE") != std::string::npos) return false;
    return true;
}

bool validCoordinate(const std::string& w, bool integer) {
    if (w.empty()) return false;
    if (w[0] == '^' || w[0] == '~') {
        if (w.size() == 1) return true;
        double v;
        return parseNumber(w.substr(1), false, v);
    }
    double v;
    return parseNumber(w, integer, v);
}

std::string withNamespace(const std::string& id) { return id.find(':') == std::string::npos ? "minecraft:" + id : id; }

bool known(const CommandContext& ctx, const std::string& registry, const std::string& id) {
    if (!ctx.names) return true;
    const std::vector<std::string>& all = ctx.names(registry);
    if (all.empty()) return true;  // (a registry nothing is known about: anything goes)
    const std::string full = withNamespace(id);
    return std::find(all.begin(), all.end(), full) != all.end();
}

ArgResult parseArgument(const CommandNode& node, const std::string& text, std::size_t pos, const CommandContext& ctx) {
    ArgResult r;
    const std::string& p = node.parser;
    const std::size_t we = wordEnd(text, pos);
    const std::string word = text.substr(pos, we - pos);
    const auto fail = [&](std::string message) {
        r.ok = false;
        r.end = pos;
        r.error = std::move(message);
        return r;
    };
    const auto done = [&](std::size_t end) {
        r.ok = true;
        r.end = end;
        return r;
    };
    const auto missing = [&] {
        r.ok = false;
        r.incomplete = true;
        r.end = text.size();
        return r;
    };
    if (p == "brigadier:integer" || p == "brigadier:double" || p == "brigadier:float") {
        if (word.empty()) return missing();
        const bool integer = p == "brigadier:integer";
        double v;
        if (!parseNumber(word, integer, v)) return fail(integer ? "Expected integer" : p == "brigadier:float" ? "Expected float" : "Expected double");
        if (node.properties.count("min") != 0 && v < std::atof(node.property("min").c_str())) return fail((integer ? "Integer" : "Value") + std::string(" must not be less than ") + node.property("min") + ", found " + word);
        if (node.properties.count("max") != 0 && v > std::atof(node.property("max").c_str())) return fail((integer ? "Integer" : "Value") + std::string(" must not be more than ") + node.property("max") + ", found " + word);
        return done(we);
    }
    if (p == "brigadier:bool") {
        if (word.empty()) return missing();
        if (word != "true" && word != "false") return fail("Invalid bool, expected true or false but found '" + word + "'");
        return done(we);
    }
    if (p == "brigadier:string") {
        const std::string type = node.property("type", "word");
        if (type == "greedy") return pos >= text.size() ? missing() : done(text.size());
        if (type == "phrase" && !word.empty() && word[0] == '"') {
            const std::size_t close = text.find('"', pos + 1);
            return close == std::string::npos ? missing() : done(close + 1);
        }
        return word.empty() ? missing() : done(we);
    }
    if (p == "minecraft:gamemode") {
        if (word.empty()) return missing();
        if (word != "survival" && word != "creative" && word != "adventure" && word != "spectator") return fail("Invalid game mode '" + word + "'");
        return done(we);
    }
    if (p == "minecraft:entity" || p == "minecraft:game_profile" || p == "minecraft:score_holder") {  // (a score holder may be * or any name too)
        if (word.empty()) return missing();
        if (word[0] == '@') {
            if (word.size() < 2) return missing();
            if (std::string("aeprsn").find(word[1]) == std::string::npos) return fail("Unknown selector type '" + word.substr(0, 2) + "'");
            std::size_t end = pos + 2;
            if (end < text.size() && text[end] == '[') {
                const std::size_t close = groupEnd(text, end);
                if (close == std::string::npos) return missing();
                end = close;
            }
            return done(end);
        }
        return done(we);
    }
    if (p == "minecraft:item_stack" || p == "minecraft:block_state" || p == "minecraft:block_predicate") {
        if (word.empty()) return missing();
        std::size_t idEnd = pos;
        while (idEnd < text.size() && text[idEnd] != ' ' && text[idEnd] != '[' && text[idEnd] != '{') ++idEnd;
        std::string id = text.substr(pos, idEnd - pos);
        const bool item = p == "minecraft:item_stack";
        if (!(p == "minecraft:block_predicate" && !id.empty() && id[0] == '#') && !known(ctx, item ? "minecraft:item" : "minecraft:block", id)) {
            return fail(std::string("Unknown ") + (item ? "item" : "block type") + " '" + withNamespace(id) + "'");
        }
        std::size_t end = idEnd;
        while (end < text.size() && (text[end] == '[' || text[end] == '{')) {
            const std::size_t close = groupEnd(text, end);
            if (close == std::string::npos) return missing();
            end = close;
        }
        return done(end);
    }
    if (p == "minecraft:block_pos" || p == "minecraft:vec3" || p == "minecraft:column_pos" || p == "minecraft:vec2" || p == "minecraft:rotation") {
        const int count = (p == "minecraft:block_pos" || p == "minecraft:vec3") ? 3 : 2;
        const bool integer = p == "minecraft:block_pos" || p == "minecraft:column_pos";
        std::size_t at = pos;
        for (int i = 0; i < count; ++i) {
            const std::size_t e = wordEnd(text, at);
            const std::string w = text.substr(at, e - at);
            if (w.empty()) return missing();
            if (!validCoordinate(w, integer && !(w[0] == '~' || w[0] == '^'))) return fail(count == 3 ? "Expected a coordinate" : "Expected a coordinate");
            if (i + 1 == count) return done(e);
            if (e >= text.size()) return missing();
            at = e + 1;
        }
    }
    if (p == "minecraft:time") {
        if (word.empty()) return missing();
        std::string number = word;
        if (!number.empty() && (number.back() == 'd' || number.back() == 's' || number.back() == 't')) number.pop_back();
        double v;
        if (!parseNumber(number, false, v)) return fail("Invalid time '" + word + "'");
        return done(we);
    }
    if (p == "minecraft:message" || p == "minecraft:component" || p == "minecraft:style" || p == "minecraft:dialog") return pos >= text.size() ? missing() : done(text.size());
    if (p == "minecraft:nbt_compound_tag") {
        if (pos >= text.size()) return missing();
        if (text[pos] != '{') return fail("Expected '{'");
        const std::size_t close = groupEnd(text, pos);
        return close == std::string::npos ? missing() : done(close);
    }
    if (p == "minecraft:nbt_path") {  // (up to a space outside brackets and quotes: Inventory[{id: "minecraft:apple"}])
        if (pos >= text.size()) return missing();
        std::size_t e = pos;
        int depth = 0;
        char quote = 0;
        for (; e < text.size(); ++e) {
            const char c = text[e];
            if (quote != 0) {
                if (c == '\\') ++e;
                else if (c == quote) quote = 0;
            } else if (c == '"' || c == '\'') {
                quote = c;
            } else if (c == '{' || c == '[') {
                ++depth;
            } else if (c == '}' || c == ']') {
                --depth;
            } else if (c == ' ' && depth <= 0) {
                break;
            }
        }
        return done(e);
    }
    if ((p == "minecraft:context_float_provider" || p == "minecraft:context_int_provider" || p == "minecraft:loot_predicate" || p == "minecraft:loot_modifier" || p == "minecraft:loot_table" ||
         p == "minecraft:feature" || p == "minecraft:nbt_tag") && pos < text.size() && (text[pos] == '{' || text[pos] == '[')) {  // (written out in place of an id)
        const std::size_t close = groupEnd(text, pos);
        return close == std::string::npos ? missing() : done(close);
    }
    if (p == "minecraft:item_predicate") {
        std::size_t end = pos;
        while (end < text.size() && text[end] != ' ' && text[end] != '[' && text[end] != '{') ++end;
        while (end < text.size() && (text[end] == '[' || text[end] == '{')) {
            end = groupEnd(text, end);
            if (end == std::string::npos) return missing();
        }
        return end == pos ? missing() : done(end);
    }
    if (p == "minecraft:nbt_tag") {
        if (pos >= text.size()) return missing();
        if (text[pos] == '{' || text[pos] == '[') {
            const std::size_t close = groupEnd(text, pos);
            return close == std::string::npos ? missing() : done(close);
        }
        return done(we);
    }
    return word.empty() ? missing() : done(we);  // every other kind (a name, an id, a score holder ...) is one word
}

// Commands of a dedicated server (and of a world open to others, which Falcon's is not): not there in singleplayer.
bool serverOnly(const std::string& name) {
    static const std::set<std::string> kNames = {"ban", "ban-ip", "banlist", "deop", "jfr", "kick", "op", "pardon", "pardon-ip", "perf", "publish", "save-off", "save-on",
                                                 "setidletimeout", "stop", "test", "transfer", "unpublish", "whitelist"};
    return kNames.count(name) != 0;
}

bool visible(const CommandTree& tree, const CommandNode& from, const CommandNode& child, bool cheats, bool singleplayer) {
    return (!child.restricted || cheats) && !(singleplayer && &from == &tree.root() && serverOnly(child.name));
}

std::vector<const CommandNode*> visibleChildren(const CommandTree& tree, const CommandNode& node, bool cheats, bool singleplayer = false) {
    std::vector<const CommandNode*> out;
    const CommandNode& from = tree.continuation(node);
    for (const auto& child : from.children) {
        if (visible(tree, from, *child, cheats, singleplayer)) out.push_back(child.get());
    }
    return out;
}

const std::vector<std::string>& colourNames() {
    static const std::vector<std::string> names = {"aqua", "black", "blue", "dark_aqua", "dark_blue", "dark_gray", "dark_green", "dark_purple",
                                                   "dark_red", "gold", "gray", "green", "light_purple", "red", "white", "yellow"};
    return names;
}

// `before`: the words typed before this one (what an id is of goes by the command it is in); `within`: some of them are this argument's own (a position's x).
std::vector<std::string> argumentCandidates(const CommandNode& node, const CommandContext& ctx, const std::string& before, bool within) {
    const std::string& p = node.parser;
    static const std::map<std::string, std::vector<std::string>> kFixed = {
        {"brigadier:bool", {"false", "true"}},
        {"minecraft:gamemode", {"adventure", "creative", "spectator", "survival"}},
        {"minecraft:entity_anchor", {"eyes", "feet"}},
        {"minecraft:heightmap", {"motion_blocking", "motion_blocking_no_leaves", "ocean_floor", "world_surface"}},
        {"minecraft:operation", {"%=", "*=", "+=", "-=", "/=", "<", "=", ">", "><"}},
        {"minecraft:swizzle", {"x", "xy", "xyz", "xz", "y", "yz", "z"}},
        {"minecraft:template_mirror", {"front_back", "left_right", "none"}},
        {"minecraft:template_rotation", {"180", "clockwise_90", "counterclockwise_90", "none"}},
        {"minecraft:swing_animation", {"none", "stab", "whack"}},
        {"minecraft:objective_criteria", {"air", "armor", "deathCount", "dummy", "food", "health", "level", "playerKillCount", "totalKillCount", "trigger", "xp"}},
    };
    if (p == "minecraft:block_pos" || p == "minecraft:vec3") return within ? std::vector<std::string>{"^", "~"} : std::vector<std::string>{"^", "^ ^ ^", "~", "~ ~ ~"};
    if (p == "minecraft:column_pos" || p == "minecraft:vec2" || p == "minecraft:rotation") return within ? std::vector<std::string>{"~"} : std::vector<std::string>{"~", "~ ~"};
    if (const auto it = kFixed.find(p); it != kFixed.end()) return it->second;
    const auto live = [&](const std::string& kind) { return ctx.live ? ctx.live(kind) : std::vector<std::string>{}; };
    const auto names = [&](const std::string& registry) { return ctx.names ? ctx.names(registry) : std::vector<std::string>{}; };
    if (p == "minecraft:entity" || p == "minecraft:game_profile" || p == "minecraft:score_holder") {
        std::vector<std::string> out = {"@a", "@p", "@r", "@s"};
        if (p == "minecraft:score_holder" || (p == "minecraft:entity" && node.property("type") != "players")) {
            out.push_back("@e");
            out.push_back("@n");
        }
        if (!ctx.playerName.empty()) out.push_back(ctx.playerName);
        if (p == "minecraft:score_holder") {
            if (node.property("amount") != "single") out.push_back("*");
            for (std::string& h : live("holder")) out.push_back(std::move(h));
        }
        return out;
    }
    if (p == "minecraft:team_color" || p == "minecraft:scoreboard_slot") {
        std::vector<std::string> out = p == "minecraft:team_color" ? std::vector<std::string>{"reset"} : std::vector<std::string>{"below_name", "list", "sidebar"};
        for (const std::string& c : colourNames()) out.push_back(p == "minecraft:team_color" ? c : "sidebar.team." + c);
        return out;
    }
    if (p == "minecraft:item_slot" || p == "minecraft:slot_source") {
        std::vector<std::string> out = {"armor.chest", "armor.feet", "armor.head", "armor.legs", "weapon.mainhand", "weapon.offhand"};
        if (p == "minecraft:slot_source") for (const char* g : {"armor.*", "container.*", "enderchest.*", "hotbar.*", "inventory.*", "weapon.*"}) out.push_back(g);
        for (int i = 0; i < 27; ++i) {
            for (const char* g : {"container.", "enderchest.", "inventory."}) out.push_back(g + std::to_string(i));
            if (i < 9) out.push_back("hotbar." + std::to_string(i));
        }
        return out;
    }
    static const std::map<std::string, std::string> kRegistry = {  // the parsers that name something of one registry
        {"minecraft:item_stack", "minecraft:item"}, {"minecraft:item_predicate", "minecraft:item"}, {"minecraft:block_state", "minecraft:block"}, {"minecraft:block_predicate", "minecraft:block"},
        {"minecraft:particle", "minecraft:particle_type"}, {"minecraft:loot_table", "minecraft:loot_table"}, {"minecraft:loot_predicate", "minecraft:predicate"},
        {"minecraft:loot_modifier", "minecraft:item_modifier"}, {"minecraft:dialog", "minecraft:dialog"}, {"minecraft:feature", "minecraft:worldgen/feature"}, {"minecraft:dimension", "minecraft:dimension"},
        {"minecraft:context_float_provider", "minecraft:context_float_provider"}, {"minecraft:context_int_provider", "minecraft:context_int_provider"}};
    if (const auto it = kRegistry.find(p); it != kRegistry.end()) return names(it->second);
    if (p == "minecraft:objective") return live("objective");
    if (p == "minecraft:team") return live("team");
    if (p == "minecraft:function") return live("function");
    if (p.starts_with("minecraft:resource") && !node.property("registry").empty()) {
        const std::string registry = node.property("registry");
        return names(registry == "minecraft:entity_type" ? "summonable" : registry);
    }
    if (p == "brigadier:string" && before.starts_with("datapack ") && node.name != "id") return live("datapack");
    if (p == "brigadier:string" && node.name == "criterion") {
        const std::size_t end = before.find_last_not_of(' ');
        return live("criterion " + (end == std::string::npos ? std::string() : before.substr(before.rfind(' ', end) + 1, end - before.rfind(' ', end))));
    }
    if (p != "minecraft:resource_location") return {};
    const std::string& n = node.name;
    if (n == "sound") return names("minecraft:sound_event");
    if (n == "template") return names("templates");
    if (n == "function") return live("function");
    if (n == "timemarker") return {"minecraft:day", "minecraft:midnight", "minecraft:night", "minecraft:noon", "minecraft:roll_village_siege", "minecraft:wake_up_from_sleep"};
    if (n == "posteffect") return {"minecraft:creeper", "minecraft:invert", "minecraft:spider"};
    if (n == "style") return {"minecraft:bowtie", "minecraft:default"};
    if (n == "source" || n == "target") return before.starts_with("place ") ? std::vector<std::string>{} : live("storage");
    if (n == "id") {
        const std::size_t bar = before.rfind("bossbar "), watch = before.rfind("stopwatch ");
        if (bar != std::string::npos && (watch == std::string::npos || bar > watch)) return live("bossbar");
        if (watch != std::string::npos) return live("stopwatch");
    }
    return {};
}

// Where the text can end in the tree: the node the next word follows and where that word starts. A word may fit several arguments of a node (teleport takes an
// entity or a position), so every way of reading the text is followed and each place it can end is kept.
struct Walk {
    const CommandNode* parent = nullptr;
    std::size_t tokenStart = 0;
    const CommandNode* pending = nullptr;  // an argument of several words that is half typed
};

void walkText(const CommandTree& tree, const CommandContext& ctx, const std::string& text, const CommandNode& node, std::size_t pos, std::vector<Walk>& out, int depth = 0) {
    if (depth > 64) return;
    if (pos >= text.size()) {
        out.push_back({&node, pos, nullptr});
        return;
    }
    const bool lastWord = text.find(' ', pos) == std::string::npos;
    if (lastWord) {  // the word being typed
        out.push_back({&node, pos, nullptr});
        return;
    }
    for (const CommandNode* child : visibleChildren(tree, node, ctx.cheats, ctx.singleplayer)) {
        if (!child->isArgument()) {
            const std::size_t n = child->name.size();
            if (text.compare(pos, n, child->name) == 0 && pos + n < text.size() && text[pos + n] == ' ') walkText(tree, ctx, text, *child, pos + n + 1, out, depth + 1);
            continue;
        }
        const ArgResult r = parseArgument(*child, text, pos, ctx);
        if (r.ok && r.end < text.size() && text[r.end] == ' ') {
            walkText(tree, ctx, text, *child, r.end + 1, out, depth + 1);
        } else if (r.incomplete) {
            out.push_back({&node, text.rfind(' ') + 1, child});
        }
    }
}

std::string smartTail(const CommandTree& tree, const CommandNode& n, bool cheats, bool singleplayer = false) {
    if (n.redirectsToRoot) return "<command>";
    if (!n.redirect.empty()) return "-> " + n.redirect.back();
    const std::vector<const CommandNode*> kids = visibleChildren(tree, n, cheats, singleplayer);
    if (kids.empty()) return "";
    const bool optional = n.executable;
    const auto usageOf = [&](const CommandNode& c) {
        std::string s = c.usageText();
        const std::string t = smartTail(tree, c, cheats, singleplayer);
        if (!t.empty()) s += " " + t;
        return s;
    };
    if (kids.size() == 1) {
        const std::string s = usageOf(*kids[0]);
        return optional ? "[" + s + "]" : s;
    }
    std::string inner;
    for (std::size_t i = 0; i < kids.size(); ++i) inner += (i == 0 ? "" : "|") + usageOf(*kids[i]);
    inner = "(" + inner + ")";
    return optional ? "[" + inner + "]" : inner;
}

}  // namespace

std::shared_ptr<const CommandTree> CommandTree::loadFromGameData(const std::filesystem::path& gameDataDir, std::string& error) {
    std::ifstream in(gameDataDir / "commands.json", std::ios::binary);
    if (!in) {
        error = "commands.json is missing";
        return nullptr;
    }
    const json doc = json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (!doc.is_object() || !doc.contains("children")) {
        error = "commands.json is not what was expected";
        return nullptr;
    }
    auto tree = std::make_shared<CommandTree>();
    tree->root_ = std::move(*readNode("", doc, false));
    tree->root_.kind = CommandNode::Kind::Root;
    // "run" ends the modifiers of /execute and starts a command of its own; the export writes it as a plain word, so it is marked here.
    const std::function<void(CommandNode&)> mark = [&](CommandNode& n) {
        if (n.name == "run" && n.kind == CommandNode::Kind::Literal && n.children.empty() && !n.executable && n.redirect.empty()) n.redirectsToRoot = true;
        for (auto& child : n.children) mark(*child);
    };
    mark(tree->root_);
    const std::function<void(CommandNode&)> link = [&](CommandNode& n) {
        n.after = &tree->find(n);
        for (auto& child : n.children) link(*child);
    };
    link(tree->root_);
    return tree;
}

const CommandNode* CommandTree::resolve(const std::vector<std::string>& path) const {
    const CommandNode* node = &root_;
    for (const std::string& step : path) {
        const CommandNode* next = nullptr;
        for (const auto& child : node->children) {
            if (child->name == step) next = child.get();
        }
        if (next == nullptr) return nullptr;
        node = next;
    }
    return node;
}

const CommandNode& CommandTree::continuation(const CommandNode& node) const { return node.after != nullptr ? *node.after : find(node); }

const CommandNode& CommandTree::find(const CommandNode& node) const {
    if (node.redirectsToRoot) return root_;
    if (node.redirect.empty()) return node;
    const CommandNode* target = resolve(node.redirect);
    return target != nullptr ? *target : node;
}

namespace {

struct ParseSearch {
    const CommandTree& tree;
    const CommandContext& ctx;
    const std::string& text;
    CommandParse best;  // the best parse so far: the complete one, or the one that got furthest
    bool done = false;
    bool haveBest = false;

    void fail(const std::vector<CommandPart>& parts, std::size_t at, const std::string& error) {
        if (haveBest && at <= best.errorAt) return;
        haveBest = true;
        best = CommandParse();
        best.parts = parts;
        best.last = parts.empty() ? &tree.root() : parts.back().node;
        best.end = at;
        best.errorAt = at;
        best.error = error;
    }

    bool descend(const CommandNode& node, std::size_t pos, std::vector<CommandPart>& parts, int depth) {
        if (depth > 64) return false;
        std::string argumentError;
        bool matchedAny = false;
        // Literals first, then the arguments, as the game tries its nodes.
        const auto& children = tree.continuation(node).children;
        for (std::size_t i = 0; i < children.size() * 2; ++i) {
            const CommandNode* const child = children[i % children.size()].get();
            if (child->isArgument() != (i >= children.size()) || !visible(tree, tree.continuation(node), *child, ctx.cheats, ctx.singleplayer)) continue;
            std::size_t end = 0;
            if (!child->isArgument()) {
                const std::size_t n = child->name.size();
                if (!(text.compare(pos, n, child->name) == 0 && (pos + n == text.size() || text[pos + n] == ' '))) continue;
                end = pos + n;
            } else {
                const ArgResult a = parseArgument(*child, text, pos, ctx);
                if (!a.ok) {
                    if (argumentError.empty() && !a.incomplete) argumentError = a.error;
                    continue;
                }
                if (!(a.end == text.size() || text[a.end] == ' ')) {
                    if (argumentError.empty()) argumentError = "Expected whitespace to end one argument, but found trailing data";
                    continue;
                }
                end = a.end;
            }
            matchedAny = true;
            parts.push_back({pos, end, child});
            if (end == text.size()) {
                if (child->executable) {
                    best = CommandParse();
                    best.parts = parts;
                    best.last = child;
                    best.end = end;
                    best.complete = true;
                    haveBest = true;
                    return true;
                }
                fail(parts, end, "command.unknown.command");  // incomplete
            } else if (end + 1 >= text.size()) {
                fail(parts, end, "command.unknown.command");  // a space and nothing after it
            } else if (child->redirectsToRoot && ctx.upToRun) {
                best = CommandParse();
                best.parts = parts;
                best.last = child;
                best.end = end;
                best.complete = haveBest = true;
                return true;
            } else if (descend(*child, end + 1, parts, depth + 1)) {
                return true;
            }
            parts.pop_back();
        }
        if (!matchedAny) fail(parts, pos, &node == &tree.root() ? "command.unknown.command" : !argumentError.empty() ? argumentError : "command.unknown.argument");
        return false;
    }
};

}  // namespace

CommandParse parseCommand(const CommandTree& tree, const CommandContext& ctx, const std::string& text) {
    ParseSearch search{tree, ctx, text, {}, false, false};
    std::vector<CommandPart> parts;
    if (text.empty()) {
        CommandParse r;
        r.last = &tree.root();
        r.error = "command.unknown.command";
        return r;
    }
    search.descend(tree.root(), 0, parts, 0);
    if (!search.haveBest) {
        search.best.last = &tree.root();
        search.best.error = "command.unknown.command";
    }
    return search.best;
}

CommandSuggestions suggestCommands(const CommandTree& tree, const CommandContext& ctx, const std::string& text) {
    CommandSuggestions out;
    std::vector<Walk> ends;
    walkText(tree, ctx, text, tree.root(), 0, ends);
    out.start = text.size();
    for (const Walk& w : ends) {
        const std::string partial = text.substr(w.tokenStart);
        const std::string partialLower = lower(partial);
        if (out.parent == nullptr || w.tokenStart < out.start) {
            out.start = w.tokenStart;
            out.parent = w.parent;
        }
        std::vector<const CommandNode*> from;
        if (w.pending != nullptr) from.push_back(w.pending);
        else from = visibleChildren(tree, *w.parent, ctx.cheats, ctx.singleplayer);
        for (const CommandNode* child : from) {
            if (!child->isArgument()) {
                if (lower(child->name).compare(0, partialLower.size(), partialLower) == 0) out.list.push_back(child->name);
                continue;
            }
            for (const std::string& candidate : argumentCandidates(*child, ctx, text.substr(0, w.tokenStart), w.pending != nullptr)) {
                const bool names = candidate.find(':') != std::string::npos;  // (an id: any part of it may be typed)
                if (names ? matchesSubStr(partialLower, candidate) : lower(candidate).compare(0, partialLower.size(), partialLower) == 0) out.list.push_back(candidate);
            }
        }
    }
    // (every ending is the same word being typed, so what a suggestion replaces starts at the same place)
    std::sort(out.list.begin(), out.list.end(), [](const std::string& a, const std::string& b) { return lower(a) < lower(b); });
    out.list.erase(std::unique(out.list.begin(), out.list.end()), out.list.end());
    return out;
}

std::vector<std::string> commandUsage(const CommandTree& tree, const CommandContext& ctx, const std::string& text) {
    std::vector<std::string> out;
    std::vector<Walk> ends;
    walkText(tree, ctx, text, tree.root(), 0, ends);
    for (const Walk& w : ends) {
        const std::string partialLower = lower(text.substr(w.tokenStart));
        std::vector<const CommandNode*> from;
        if (w.pending != nullptr) from.push_back(w.pending);
        else from = visibleChildren(tree, *w.parent, ctx.cheats, ctx.singleplayer);
        for (const CommandNode* child : from) {
            if (!child->isArgument() && lower(child->name).compare(0, partialLower.size(), partialLower) != 0) continue;
            std::string s = child->usageText();
            const std::string tail = smartTail(tree, *child, ctx.cheats, ctx.singleplayer);
            if (!tail.empty()) s += " " + tail;
            if (std::find(out.begin(), out.end(), s) == out.end()) out.push_back(std::move(s));
        }
    }
    return out;
}

std::string commandUsageLine(const CommandTree& tree, const CommandNode& command, bool cheats) {
    std::string s = "/" + command.name;
    const std::string t = smartTail(tree, command, cheats);
    if (!t.empty()) s += " " + t;
    return s;
}

}  // namespace falcon
