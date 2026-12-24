#include "falcon/game/scoreboard.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

namespace falcon {

Objective* Scoreboard::objective(const std::string& name) {
    for (Objective& o : objectives) {
        if (o.name == name) return &o;
    }
    return nullptr;
}

const Objective* Scoreboard::objective(const std::string& name) const { return const_cast<Scoreboard*>(this)->objective(name); }

void Scoreboard::removeObjective(const std::string& name) {
    std::erase_if(objectives, [&](const Objective& o) { return o.name == name; });
    for (auto& [holder, values] : scores) values.erase(name);
    std::erase_if(looks, [&](const auto& e) { return e.first.second == name; });
    std::erase_if(scores, [](const auto& entry) { return entry.second.empty(); });
    if (sidebar == name) sidebar.clear();
    std::erase_if(displays, [&](const auto& d) { return d.second == name; });
}

std::optional<int> Scoreboard::score(const std::string& holder, const std::string& objective) const {
    const auto h = scores.find(holder);
    if (h == scores.end()) return std::nullopt;
    const auto v = h->second.find(objective);
    if (v == h->second.end()) return std::nullopt;
    return v->second;
}

bool Scoreboard::reset(const std::string& holder, const std::string& objective) {
    const auto h = scores.find(holder);
    if (h == scores.end()) return false;
    const bool had = objective.empty() ? !h->second.empty() : h->second.erase(objective) != 0;
    std::erase_if(looks, [&](const auto& e) { return e.first.first == holder && (objective.empty() || e.first.second == objective); });
    if (objective.empty() || h->second.empty()) scores.erase(h);
    return had;
}

std::string Scoreboard::scoreText(const std::string& holder, const std::string& objectiveName, int value, const std::string& plain) const {
    std::string f;
    if (const auto it = looks.find({holder, objectiveName}); it != looks.end()) f = it->second.format;
    if (const Objective* o = objective(objectiveName); f.empty() && o != nullptr) f = o->numberFormat;
    if (f == "blank") return {};
    if (f.rfind("fixed:", 0) == 0) return f.substr(6);
    return (f.rfind("styled:", 0) == 0 ? f.substr(7) : plain) + std::to_string(value);
}

std::vector<std::string> Scoreboard::tracked() const {
    std::vector<std::string> out;
    for (const auto& [holder, values] : scores) {
        if (!values.empty()) out.push_back(holder);
    }
    return out;
}

const std::string& Scoreboard::sidebarFor(const std::string& holder) const {
    if (const Team* mine = teamOf(holder)) {  // (DisplaySlot.teamColorToSlot)
        if (const auto it = displays.find("sidebar.team." + mine->color); it != displays.end() && !it->second.empty()) return it->second;
    }
    return sidebar;
}

std::vector<std::pair<std::string, int>> Scoreboard::sidebarRows(const std::string& shown) const {
    const std::string& sidebar = shown.empty() ? this->sidebar : shown;
    std::vector<std::pair<std::string, int>> rows;
    if (objective(sidebar) == nullptr) return rows;
    for (const auto& [holder, values] : scores) {
        const auto v = values.find(sidebar);
        if (v != values.end() && !(holder.size() > 0 && holder[0] == '#')) rows.emplace_back(holder, v->second);
    }
    const auto lessIgnoringCase = [](const std::string& a, const std::string& b) {
        return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) < std::tolower(static_cast<unsigned char>(y)); });
    };
    std::stable_sort(rows.begin(), rows.end(), [&](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : lessIgnoringCase(a.first, b.first); });
    if (rows.size() > 15) rows.resize(15);
    return rows;
}

// Kept as the game's scoreboard.dat lays it out: Objectives, PlayerScores, DisplaySlots.
NbtTag Scoreboard::toNbt() const {
    std::vector<NbtTag> objs, values;
    for (const Objective& o : objectives) {
        NbtTag t = NbtTag::compound();
        t.put("Name", NbtTag::ofString(o.name)).put("CriteriaName", NbtTag::ofString(o.criteria)).put("DisplayName", NbtTag::ofString(o.displayName));
        t.put("RenderType", NbtTag::ofString(o.hearts ? "hearts" : "integer"));
        if (!o.numberFormat.empty()) t.put("format", NbtTag::ofString(o.numberFormat));
        if (o.autoUpdate) t.put("display_auto_update", NbtTag::ofBool(true));
        objs.push_back(std::move(t));
    }
    for (const auto& [holder, scoresOf] : scores) {
        for (const auto& [obj, value] : scoresOf) {
            NbtTag t = NbtTag::compound();
            t.put("Name", NbtTag::ofString(holder)).put("Objective", NbtTag::ofString(obj)).put("Score", NbtTag::ofInteger(NbtTag::Type::Int, value));
            const auto look = looks.find({holder, obj});
            t.put("Locked", NbtTag::ofBool(look == looks.end() || !look->second.unlocked));
            if (look != looks.end() && !look->second.name.empty()) t.put("display", NbtTag::ofString(look->second.name));
            if (look != looks.end() && !look->second.format.empty()) t.put("format", NbtTag::ofString(look->second.format));
            values.push_back(std::move(t));
        }
    }
    NbtTag out = NbtTag::compound();
    out.put("Objectives", NbtTag::ofList(std::move(objs))).put("PlayerScores", NbtTag::ofList(std::move(values)));
    NbtTag slots = NbtTag::compound();
    if (!sidebar.empty()) slots.put("sidebar", NbtTag::ofString(sidebar));
    for (const auto& [slot, objective] : displays) {
        if (!objective.empty()) slots.put(slot, NbtTag::ofString(objective));
    }
    out.put("DisplaySlots", std::move(slots));
    std::vector<NbtTag> teamList;  // (the game's own team NBT)
    for (const Team& t : teams) {
        NbtTag n = NbtTag::compound();
        n.put("Name", NbtTag::ofString(t.name)).put("DisplayName", NbtTag::ofString(t.displayName)).put("TeamColor", NbtTag::ofString(t.color));
        n.put("MemberNamePrefix", NbtTag::ofString(t.prefix)).put("MemberNameSuffix", NbtTag::ofString(t.suffix));
        n.put("AllowFriendlyFire", NbtTag::ofBool(t.friendlyFire)).put("SeeFriendlyInvisibles", NbtTag::ofBool(t.seeFriendlyInvisibles));
        n.put("NameTagVisibility", NbtTag::ofString(t.nametagVisibility)).put("DeathMessageVisibility", NbtTag::ofString(t.deathMessageVisibility));
        n.put("CollisionRule", NbtTag::ofString(t.collisionRule));
        std::vector<NbtTag> players;
        for (const std::string& m : t.members) players.push_back(NbtTag::ofString(m));
        n.put("Players", NbtTag::ofList(std::move(players)));
        teamList.push_back(std::move(n));
    }
    out.put("Teams", NbtTag::ofList(std::move(teamList)));
    return out;
}

Team* Scoreboard::team(const std::string& name) {
    for (Team& t : teams) {
        if (t.name == name) return &t;
    }
    return nullptr;
}

const Team* Scoreboard::teamOf(const std::string& holder) const {
    for (const Team& t : teams) {
        if (std::find(t.members.begin(), t.members.end(), holder) != t.members.end()) return &t;
    }
    return nullptr;
}

bool Scoreboard::leaveTeam(const std::string& holder) {
    for (Team& t : teams) {
        if (const auto it = std::find(t.members.begin(), t.members.end(), holder); it != t.members.end()) {
            t.members.erase(it);
            return true;
        }
    }
    return false;
}

std::string Scoreboard::formatName(const std::string& holder, const std::string& shown) const {
    const Team* t = teamOf(holder);
    if (t == nullptr) return shown.empty() ? holder : shown;
    static const std::pair<const char*, char> kCodes[] = {{"black", '0'}, {"dark_blue", '1'}, {"dark_green", '2'}, {"dark_aqua", '3'}, {"dark_red", '4'}, {"dark_purple", '5'},
                                                          {"gold", '6'}, {"gray", '7'}, {"dark_gray", '8'}, {"blue", '9'}, {"green", 'a'}, {"aqua", 'b'},
                                                          {"red", 'c'}, {"light_purple", 'd'}, {"yellow", 'e'}, {"white", 'f'}};
    std::string colour;
    for (const auto& [name, code] : kCodes) {
        if (t->color == name) colour = std::string("\xC2\xA7") + code;
    }
    return t->prefix + colour + (shown.empty() ? holder : shown) + (colour.empty() ? "" : "\xC2\xA7r") + t->suffix;
}

void Scoreboard::fromNbt(const NbtTag& tag) {
    *this = Scoreboard();
    if (const NbtTag* list = tag.get("Teams")) {
        for (const NbtTag& t : list->items) {
            Team team;
            team.name = t.getString("Name");
            team.displayName = t.getString("DisplayName", team.name);
            team.color = t.getString("TeamColor", "reset");
            team.prefix = t.getString("MemberNamePrefix");
            team.suffix = t.getString("MemberNameSuffix");
            team.friendlyFire = t.getBool("AllowFriendlyFire", true);
            team.seeFriendlyInvisibles = t.getBool("SeeFriendlyInvisibles", true);
            team.nametagVisibility = t.getString("NameTagVisibility", "always");
            team.deathMessageVisibility = t.getString("DeathMessageVisibility", "always");
            team.collisionRule = t.getString("CollisionRule", "always");
            if (const NbtTag* players = t.get("Players")) {
                for (const NbtTag& m : players->items) team.members.push_back(m.text);
            }
            teams.push_back(std::move(team));
        }
    }
    if (const NbtTag* list = tag.get("Objectives")) {
        for (const NbtTag& t : list->items) objectives.push_back({t.getString("Name"), t.getString("CriteriaName", "dummy"), t.getString("DisplayName"), t.getString("RenderType") == "hearts", t.getString("format"), t.getBool("display_auto_update")});
    }
    if (const NbtTag* list = tag.get("PlayerScores")) {
        for (const NbtTag& t : list->items) {
            if (objective(t.getString("Objective")) == nullptr) continue;
            scores[t.getString("Name")][t.getString("Objective")] = static_cast<int>(t.getInt("Score"));
            Look look{!t.getBool("Locked", true), t.getString("display"), t.getString("format")};
            if (look.unlocked || !look.name.empty() || !look.format.empty()) looks[{t.getString("Name"), t.getString("Objective")}] = std::move(look);
        }
    }
    displays.clear();
    if (const NbtTag* slots = tag.get("DisplaySlots")) {
        sidebar = slots->getString("sidebar");
        for (const auto& [slot, objective] : slots->fields) {
            if (slot != "sidebar") displays[slot] = objective.text;
        }
    }
}

std::optional<std::pair<int, int>> scoreOperation(const std::string& op, int a, int b) {
    // (Java's int arithmetic wraps: done in unsigned to stay defined)
    const auto wrap = [](long long v) { return static_cast<int>(static_cast<unsigned int>(static_cast<unsigned long long>(v))); };
    if (op == "=") return std::pair{b, b};
    if (op == "+=") return std::pair{wrap(static_cast<long long>(a) + b), b};
    if (op == "-=") return std::pair{wrap(static_cast<long long>(a) - b), b};
    if (op == "*=") return std::pair{wrap(static_cast<long long>(a) * b), b};
    if (op == "/=" || op == "%=") {  // Math.floorDiv and Math.floorMod
        if (b == 0) return std::nullopt;
        const long long q = static_cast<long long>(a) / b, r = static_cast<long long>(a) % b;
        const bool adjust = r != 0 && ((r < 0) != (b < 0));
        return op == "/=" ? std::pair{wrap(adjust ? q - 1 : q), b} : std::pair{static_cast<int>(adjust ? r + b : r), b};
    }
    if (op == "<") return std::pair{std::min(a, b), b};
    if (op == ">") return std::pair{std::max(a, b), b};
    if (op == "><") return std::pair{b, a};
    return std::nullopt;
}

std::optional<IntRange> parseIntRange(const std::string& text) {
    const auto number = [](const std::string& s) -> std::optional<int> {
        if (s.empty()) return std::nullopt;
        char* end = nullptr;
        const long v = std::strtol(s.c_str(), &end, 10);
        if (*end != '\0') return std::nullopt;
        return static_cast<int>(v);
    };
    IntRange r;
    const std::size_t dots = text.find("..");
    if (dots == std::string::npos) {
        r.min = r.max = number(text);
        if (!r.min) return std::nullopt;
        return r;
    }
    const std::string lo = text.substr(0, dots), hi = text.substr(dots + 2);
    if (lo.empty() && hi.empty()) return std::nullopt;  // (argument.range.empty)
    r.min = number(lo);
    r.max = number(hi);
    if ((!lo.empty() && !r.min) || (!hi.empty() && !r.max) || (r.min && r.max && *r.min > *r.max)) return std::nullopt;
    return r;
}

std::array<double, 3> localToWorld(const std::array<double, 3>& origin, float yaw, float pitch, double left, double up, double forwards) {
    constexpr float kRad = 3.14159265358979323846f / 180.0f;
    const float f = std::cos((yaw + 90.0f) * kRad), f1 = std::sin((yaw + 90.0f) * kRad);
    const float f2 = std::cos(-pitch * kRad), f3 = std::sin(-pitch * kRad);
    const float f4 = std::cos((-pitch + 90.0f) * kRad), f5 = std::sin((-pitch + 90.0f) * kRad);
    const double fw[3] = {f * f2, f3, f1 * f2}, upv[3] = {f * f4, f5, f1 * f4};
    const double lf[3] = {-(fw[1] * upv[2] - fw[2] * upv[1]), -(fw[2] * upv[0] - fw[0] * upv[2]), -(fw[0] * upv[1] - fw[1] * upv[0])};  // -(forward x up)
    return {origin[0] + fw[0] * forwards + upv[0] * up + lf[0] * left, origin[1] + fw[1] * forwards + upv[1] * up + lf[1] * left,
            origin[2] + fw[2] * forwards + upv[2] * up + lf[2] * left};
}

std::pair<float, float> facingRotation(const std::array<double, 3>& from, const std::array<double, 3>& to) {
    const double dx = to[0] - from[0], dy = to[1] - from[1], dz = to[2] - from[2];
    const auto wrap = [](float d) {
        d = std::fmod(d, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    const float pitch = wrap(static_cast<float>(-(std::atan2(dy, std::sqrt(dx * dx + dz * dz)) * 180.0 / 3.14159265358979323846)));
    const float yaw = wrap(static_cast<float>(std::atan2(dz, dx) * 180.0 / 3.14159265358979323846) - 90.0f);
    return {yaw, pitch};
}

}  // namespace falcon
