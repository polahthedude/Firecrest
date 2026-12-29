#pragma once

// The runner of the game's commands: the arguments, selectors and places every command reads (game_commands.cpp has most of them, game_commands_more.cpp the
// ones about data packs, attributes, the clock and the like).
#include "falcon/world/collision_shapes.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/assets/snbt.hpp"
#include "falcon/game/command_tree.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/util/text_util.hpp"
#include "game_session_internal.hpp"

#include <algorithm>
#include <nlohmann/json.hpp>
#include <fstream>
#include <functional>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <tuple>
#include <unordered_map>

#include "falcon/game/command_data.hpp"

namespace falcon {


namespace {
inline constexpr const char* kSection = "\xC2\xA7";

inline std::string lowerCase(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::string stripNamespace(std::string s) {
    if (s.rfind("minecraft:", 0) == 0) s.erase(0, 10);
    return s;
}

// A chest or hopper cart's Items, as /summon and /data give them.
inline void setCartItems(Mob& cart, const NbtTag& items) {
    for (int i = 0; i < cart.cartItems->size(); ++i) cart.cartItems->item(i) = ItemStack();
    for (const NbtTag& e : items.items) {
        const int slot = static_cast<int>(e.getInt("Slot"));
        const auto it = itemRegistry().find(stripNamespace(e.getString("id")));
        if (it && slot >= 0 && slot < cart.cartItems->size()) cart.cartItems->item(slot) = ItemStack(*it, std::max(1, static_cast<int>(e.getInt("count", 1))));
    }
}

// "Gave %s %s to %s" with its arguments: %s (and %1$s ...) in order.
inline std::string fill(std::string pattern, const std::vector<std::string>& args) {
    std::string out;
    std::size_t next = 0;
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] != '%' || i + 1 >= pattern.size()) {
            out += pattern[i];
            continue;
        }
        if (pattern[i + 1] == '%') {
            out += '%';
            ++i;
        } else if (pattern[i + 1] == 's') {
            if (next < args.size()) out += args[next++];
            ++i;
        } else if (std::isdigit(static_cast<unsigned char>(pattern[i + 1])) && i + 3 < pattern.size() && pattern[i + 2] == '$' && pattern[i + 3] == 's') {
            const std::size_t n = static_cast<std::size_t>(pattern[i + 1] - '1');
            if (n < args.size()) out += args[n];
            i += 3;
        } else {
            out += pattern[i];
        }
    }
    return out;
}

inline std::string decimals(double v) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%f", v);
    return buf;
}
}  // namespace

std::optional<ItemStack> itemStackArgument(std::string id, int count);
std::string legacyText(const StyledText& styled);

struct CommandRunner {
    GameSession& s;
    std::vector<std::string> literals;                       // the words typed as they are
    std::vector<std::pair<std::string, std::string>> args;   // argument node name -> its text
    std::string command;                                     // "give"

    // ---- where the command runs from (CommandSourceStack): who runs it, the place, the facing, the anchor ----
    struct Source {
        int mob = 0;  // 0: the player; else the mob's id (/execute as)
        double x = 0, y = 0, z = 0;
        float yaw = 0, pitch = 0;
        bool eyes = false;  // anchored eyes
        int dimension = -1;  // /execute in: another dimension than the player's (-1: here)
    };
    Source src;
    // The function a command runs in: what its /return gave, and how deep it is nested. A command in a function says nothing (CommandSourceStack.withSuppressedOutput).
    struct Frame {
        bool done = false, ok = true;
        int value = 0, depth = 0;
        std::string* said = nullptr;  // (a command block's: where the last thing said goes)
    };
    Frame* frame = nullptr;
    std::string providerError;
    int result = 1;       // the command's result (/execute store result): 1 unless the command says
    bool failed = false;  // the command failed (fail() was called)
    bool keepJigsaws = false, withEntities = true;  // (placeMade: a jigsaw block's Keep Jigsaws, a structure block's Include Entities)

    // ---- output ----
    void say(const std::string& text) {
        if (frame != nullptr && frame->said != nullptr) *frame->said = text;
        if (frame == nullptr && s.gameRuleOn("send_command_feedback")) s.addChatMessage(text);
    }
    [[nodiscard]] bool silent() const { return frame != nullptr && frame->said == nullptr; }  // say() goes nowhere, so what is long to write need not be written
    void tell(const std::string& text) { s.addChatMessage(text); }  // what is said to the player (/say, /tellraw), whatever the feedback rule
    void fail(const std::string& text) {
        failed = true;
        if (frame != nullptr && frame->said != nullptr) *frame->said = std::string(kSection) + "c" + text;
        if (frame == nullptr) s.addChatMessage(std::string(kSection) + "c" + text);
    }
    [[nodiscard]] std::string tr(const std::string& key, const std::vector<std::string>& values = {}) const {
        // (what these answer is only ever for say() and fail(): not looked up where they go nowhere, thousands of times a second with some packs)
        if (silent() && (key.starts_with("commands.data.") || key.starts_with("commands.scoreboard.") || key.starts_with("commands.execute.") || key.starts_with("commands.function.") || key.starts_with("commands.tag."))) return {};
        return fill(s.services_.language.get(key), values);
    }
    void unsupported(const std::string& what) { fail("Firecrest cannot run " + what + " yet: it needs " + std::string(what == "/time" || what == "/weather" ? "a day and weather" : "something Firecrest does not have")); }

    // ---- arguments ----
    [[nodiscard]] const std::string* find(const std::string& name) const {
        for (const auto& a : args) {
            if (a.first == name) return &a.second;
        }
        return nullptr;
    }
    [[nodiscard]] bool has(const std::string& literal) const { return std::find(literals.begin(), literals.end(), literal) != literals.end(); }
    [[nodiscard]] std::string arg(const std::string& name, const std::string& fallback = "") const {
        const std::string* v = find(name);
        return v != nullptr ? *v : fallback;
    }

    // ---- selectors ----
    struct Selector {
        char kind = 'N';  // s p a r e n, or N for a name
        std::string name;
        std::multimap<std::string, std::string> options;  // (tag= and the like may come more than once)
        std::string error;
        // Made ready for the entities it is asked of, which are many: a data pack asks every tick.
        struct Test {
            std::string_view key;  // (of `options`)
            std::string value;     // without its !
            bool negate = false;
        };
        std::vector<Test> tests;   // what optionsPass looks at, the quick ones first
        bool box = false;          // dx, dy or dz is given
        mutable std::map<const void*, bool> types;  // the species asked about so far: whether type= lets them by
    };
    using SelectorPtr = std::shared_ptr<const Selector>;
    // Read once and kept, like the commands themselves (CommandCache).
    [[nodiscard]] SelectorPtr selector(const std::string& text) const;
    [[nodiscard]] static Selector readSelector(const std::string& text) {
        Selector sel;
        if (text.empty() || text[0] != '@') {
            sel.name = text;
            return sel;
        }
        sel.kind = text.size() > 1 ? text[1] : 's';
        if (text.size() > 3 && text[2] == '[') {
            const std::string inner = text.substr(3, text.size() - 4);
            std::size_t start = 0;
            int depth = 0;
            for (std::size_t i = 0; i <= inner.size(); ++i) {
                if (i < inner.size() && (inner[i] == '[' || inner[i] == '{')) ++depth;
                if (i < inner.size() && (inner[i] == ']' || inner[i] == '}')) --depth;
                if (i == inner.size() || (inner[i] == ',' && depth == 0)) {
                    std::string pair = inner.substr(start, i - start);
                    start = i + 1;
                    while (!pair.empty() && pair.front() == ' ') pair.erase(0, 1);
                    while (!pair.empty() && pair.back() == ' ') pair.pop_back();
                    if (pair.empty()) continue;
                    const std::size_t eq = pair.find('=');
                    if (eq == std::string::npos) {
                        sel.error = "Expected value for option '" + pair + "'";
                        continue;
                    }
                    sel.options.emplace(pair.substr(0, eq), pair.substr(eq + 1));
                }
            }
        }
        return sel;
    }
    [[nodiscard]] static SelectorPtr readySelector(const std::string& text) {
        const auto sel = std::make_shared<Selector>(readSelector(text));
        static constexpr std::string_view kElsewhere[] = {"type", "distance", "limit", "sort", "x", "y", "z", "dx", "dy", "dz"};
        static constexpr std::string_view kSlow[] = {"team", "scores", "advancements", "predicate", "nbt"};  // (these last, in this order)
        const auto cost = [](std::string_view key) { return std::find(std::begin(kSlow), std::end(kSlow), key) == std::end(kSlow) ? -1 : std::find(std::begin(kSlow), std::end(kSlow), key) - std::begin(kSlow); };
        for (const auto& [key, raw] : sel->options) {
            if (key == "dx" || key == "dy" || key == "dz") sel->box = true;
            if (std::find(std::begin(kElsewhere), std::end(kElsewhere), key) != std::end(kElsewhere)) continue;
            const bool negate = !raw.empty() && raw[0] == '!';
            sel->tests.push_back({key, raw.substr(negate ? 1 : 0), negate});
        }
        std::stable_sort(sel->tests.begin(), sel->tests.end(), [&](const Selector::Test& a, const Selector::Test& b) { return cost(a.key) < cost(b.key); });
        return sel;
    }
    // type=... accepts a name or a !name, and may come more than once; true if the kind of entity passes them all.
    [[nodiscard]] bool typePasses(const Selector& sel, const std::string& type) {
        return selectorTypesPass(sel.options, [&](const std::string& wanted) { return typeIs(wanted, type); });
    }
    // distance=..5, 5.., 2..5, 3: of where the command runs (the player's feet unless /execute moved it); true if the point passes.
    [[nodiscard]] bool distancePasses(const Selector& sel, double x, double y, double z) const {
        const auto it = sel.options.find("distance");
        if (it == sel.options.end()) return true;
        const auto o = selectorOrigin(sel);
        const double d = std::sqrt((x - o[0]) * (x - o[0]) + (y - o[1]) * (y - o[1]) + (z - o[2]) * (z - o[2]));
        const std::string& r = it->second;
        const std::size_t dots = r.find("..");
        if (dots == std::string::npos) return std::fabs(d - std::atof(r.c_str())) < 0.5;
        const std::string lo = r.substr(0, dots), hi = r.substr(dots + 2);
        return (lo.empty() || d >= std::atof(lo.c_str())) && (hi.empty() || d <= std::atof(hi.c_str()));
    }
    // MinMaxBounds: "5", "..5", "5..", "2..5"; true if v is within.
    [[nodiscard]] static bool inRange(const std::string& r, double v) {
        const std::size_t dots = r.find("..");
        if (dots == std::string::npos) return std::fabs(v - std::atof(r.c_str())) < 1e-9;
        const std::string lo = r.substr(0, dots), hi = r.substr(dots + 2);
        return (lo.empty() || v >= std::atof(lo.c_str())) && (hi.empty() || v <= std::atof(hi.c_str()));
    }
    // The selector's own place (x=, y=, z=: the command's place where not given).
    [[nodiscard]] std::array<double, 3> selectorOrigin(const Selector& sel) const {
        std::array<double, 3> o{src.x, src.y, src.z};
        for (int i = 0; i < 3; ++i) {
            if (const auto it = sel.options.find(std::string(1, "xyz"[i])); it != sel.options.end()) o[static_cast<std::size_t>(i)] = std::atof(it->second.c_str());
        }
        return o;
    }
    // EntitySelectorOptions beyond type, distance and limit: dx/dy/dz (a box from the origin), name, gamemode, level, x_rotation, y_rotation,
    // scores, tag (each one given must hold; !x not). `isPlayer` with the player's own facts, else the mob's.
    [[nodiscard]] bool optionsPass(const Selector& sel, bool isPlayer, const Mob* m, double x, double y, double z, double width, double height, float yaw, float pitch, const ItemEntity* item = nullptr) {
        if (sel.box) {  // (the box grows from the origin by dx, dy, dz; the entity's box must touch it)
            const auto o = selectorOrigin(sel);
            const auto d = [&](const char* k) { const auto it = sel.options.find(k); return it == sel.options.end() ? 0.0 : std::atof(it->second.c_str()); };
            const double ax0 = std::min(o[0], o[0] + d("dx")), ax1 = std::max(o[0], o[0] + d("dx")) + 1.0, ay0 = std::min(o[1], o[1] + d("dy")), ay1 = std::max(o[1], o[1] + d("dy")) + 1.0,
                         az0 = std::min(o[2], o[2] + d("dz")), az1 = std::max(o[2], o[2] + d("dz")) + 1.0;
            if (x + width / 2 < ax0 || x - width / 2 > ax1 || y + height < ay0 || y > ay1 || z + width / 2 < az0 || z - width / 2 > az1) return false;
        }
        for (const auto& [key, value, negate] : sel.tests) {
            bool ok = true;
            if (key == "name") ok = isPlayer && lowerCase(value) == lowerCase(s.services_.playerName);
            else if (key == "gamemode") {
                static const char* const kModes[4] = {"survival", "creative", "adventure", "spectator"};
                ok = isPlayer && value == kModes[std::clamp(s.info_.gameType, 0, 3)];
            } else if (key == "level") ok = isPlayer && inRange(value, s.vitals_.level);
            else if (key == "x_rotation") ok = inRange(value, pitch);
            else if (key == "y_rotation") {
                float w = std::fmod(yaw + 180.0f, 360.0f);
                if (w < 0.0f) w += 360.0f;
                ok = inRange(value, w - 180.0f);
            } else if (key == "tag") {
                const std::vector<std::string>& tags = isPlayer ? s.playerTags_ : item != nullptr ? item->tags : m->tags;
                ok = value.empty() ? tags.empty() : std::find(tags.begin(), tags.end(), value) != tags.end();
            } else if (key == "nbt") {  // nbt={...}: the entity's data holds every entry given
                const auto pattern = parseSnbt(value);
                ok = pattern && nbtMatches(*pattern, item != nullptr ? itemNbt(*item, &*pattern) : entityNbt(isPlayer, m, &*pattern));
            } else if (key == "team") {  // team= none, team=! any, team=x that one
                const Team* t = s.scoreboard_.teamOf(isPlayer ? s.services_.playerName : item != nullptr ? itemHolder(*item) : mobHolder(*m));
                ok = value.empty() ? t == nullptr : t != nullptr && t->name == value;  // ("team=" is no team, so "team=!" is any)
            } else if (key == "scores") {  // {objective=range,...}
                const std::string holder = isPlayer ? s.services_.playerName : item != nullptr ? itemHolder(*item) : mobHolder(*m);
                std::string inner = value.size() >= 2 ? value.substr(1, value.size() - 2) : std::string();
                for (std::size_t start = 0; start <= inner.size() && ok;) {
                    const std::size_t comma = inner.find(',', start);
                    const std::string pair = inner.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                    start = comma == std::string::npos ? inner.size() + 1 : comma + 1;
                    const std::size_t eq = pair.find('=');
                    if (eq == std::string::npos) continue;
                    bool found = false;
                    int score = 0;
                    if (const auto h = s.scoreboard_.scores.find(holder); h != s.scoreboard_.scores.end()) {
                        if (const auto sc = h->second.find(pair.substr(0, eq)); sc != h->second.end()) found = true, score = sc->second;
                    }
                    ok = found && inRange(pair.substr(eq + 1), score);
                }
                if (!ok) return false;
                continue;  // (scores takes no !)
            } else if (key == "advancements") {  // {id=true|false, id={criterion=true|false}}: only the player has any
                if (!isPlayer) return false;
                std::string inner = value.size() >= 2 ? value.substr(1, value.size() - 2) : std::string();
                std::size_t at = 0;
                const auto strip = [](std::string t) {
                    while (!t.empty() && t.front() == ' ') t.erase(t.begin());
                    while (!t.empty() && t.back() == ' ') t.pop_back();
                    return t.rfind("minecraft:", 0) == 0 ? t.substr(10) : t;
                };
                while (at < inner.size() && ok) {
                    const std::size_t eq = inner.find('=', at);
                    if (eq == std::string::npos) break;
                    const std::string id = strip(inner.substr(at, eq - at));
                    std::size_t end = eq + 1;
                    if (end < inner.size() && inner[end] == '{') {  // (its criteria)
                        const std::size_t close = inner.find('}', end);
                        const std::string crits = inner.substr(end + 1, (close == std::string::npos ? inner.size() : close) - end - 1);
                        for (std::size_t c = 0; c <= crits.size() && ok;) {
                            const std::size_t comma = crits.find(',', c);
                            const std::string pair = crits.substr(c, comma == std::string::npos ? std::string::npos : comma - c);
                            c = comma == std::string::npos ? crits.size() + 1 : comma + 1;
                            const std::size_t ceq = pair.find('=');
                            if (ceq == std::string::npos) continue;
                            ok = s.hasAdvancement(id + "#" + strip(pair.substr(0, ceq))) == (strip(pair.substr(ceq + 1)) == "true");
                        }
                        end = close == std::string::npos ? inner.size() : close + 1;
                    } else {
                        const std::size_t comma = inner.find(',', end);
                        const std::string want = strip(inner.substr(end, comma == std::string::npos ? std::string::npos : comma - end));
                        ok = s.hasAdvancement(id) == (want == "true");
                        end = comma == std::string::npos ? inner.size() : comma;
                    }
                    at = end < inner.size() && inner[end] == ',' ? end + 1 : end;
                }
                if (!ok) return false;
                continue;  // (advancements takes no !)
            } else if (key == "predicate") {
                const auto predicate = dataArgument("predicate", value);
                if (!predicate) {
                    fail(tr("argument.resource_or_id.no_such_element", {withNamespace(value), "minecraft:predicate"}));
                    return false;
                }
                ok = predicateMet(*predicate, isPlayer ? 0 : item != nullptr ? kItem + item->id : m->id);
            } else {
                continue;
            }
            if (ok == negate) return false;
        }
        return true;
    }
    [[nodiscard]] bool selectorOptionsKnown(const Selector& sel) {
        static const char* const kKnown[] = {"type", "distance", "limit", "sort", "x", "y", "z", "dx", "dy", "dz", "name", "gamemode", "level", "x_rotation", "y_rotation", "tag", "scores", "team", "nbt", "advancements", "predicate"};
        for (const auto& [key, value] : sel.options) {
            if (std::find_if(std::begin(kKnown), std::end(kKnown), [&](const char* k) { return key == k; }) == std::end(kKnown)) {
                fail("Firecrest does not know the selector option '" + key + "' yet");
                return false;
            }
        }
        if (!sel.error.empty()) {
            fail(sel.error);
            return false;
        }
        return true;
    }
    // True if the selector picks the player (the only one there is); `report` prints the game's "No player was found" otherwise.
    bool picksPlayer(const std::string& text, bool report = true) {
        const SelectorPtr read = selector(text);
        const Selector& sel = *read;
        if (!selectorOptionsKnown(sel)) return false;
        bool yes = false;
        if (sel.kind == 'N') yes = lowerCase(sel.name) == lowerCase(s.services_.playerName);
        else yes = (sel.kind != 's' || src.mob == 0) && typePasses(sel, "player") && distancePasses(sel, s.player_.x, s.player_.y, s.player_.z) &&
                   optionsPass(sel, true, nullptr, s.player_.x, s.player_.y, s.player_.z, 0.6, 1.8, s.player_.yaw, s.player_.pitch);
        if (!yes && report) fail(tr("argument.entity.notfound.player"));
        return yes;
    }
    // What a selector finds: the player and the mobs. @s is whoever runs the command; @p and @n the nearest, @r the player.
    struct Found {
        int mob = 0;  // 0: the player; from kItem on: an item lying about
        double x = 0, y = 0, z = 0;
        float yaw = 0, pitch = 0;
        double eyeY = 0;
    };
    static constexpr int kItem = 1 << 30;
    [[nodiscard]] ItemEntity* itemOf(int mob) {
        if (mob < kItem) return nullptr;
        for (ItemEntity& e : mob - kItem >= GameSession::kMarkerIds ? s.markers_ : s.itemEntities_.items()) {
            if (e.id == mob - kItem && !e.gone()) return &e;
        }
        return nullptr;
    }
    [[nodiscard]] static std::string itemHolder(const ItemEntity& e) { return "item:" + std::to_string(e.id); }
    int addMarker(double x, double y, double z) {
        ItemEntity e;
        e.x = x, e.y = y, e.z = z;
        e.marker = std::make_shared<NbtTag>(NbtTag::compound());
        s.placeKept(std::move(e));
        return kItem + s.markers_.back().id;
    }
    // `items`: the items lying about and the markers too, for the commands that can do something with one. The others know the player and the mobs only.
    // ponytail: arrows, orbs, lit TNT and falling blocks are found by /kill alone.
    std::vector<Found> entities(const Selector& sel, bool items = false) {
        std::vector<Found> out;
        // (in another dimension: a selector that asks for a place looks there, where nothing is loaded)
        if (elsewhere() && std::any_of(sel.options.begin(), sel.options.end(), [](const auto& o) { return o.first == "distance" || (o.first.size() <= 2 && o.first.back() >= 'x' && o.first.back() <= 'z'); })) return out;
        const Found player{0, s.player_.x, s.player_.y, s.player_.z, s.player_.yaw, s.player_.pitch, s.player_.eyeY()};
        const auto playerPasses = [&] {
            return typePasses(sel, "player") && distancePasses(sel, player.x, player.y, player.z) && optionsPass(sel, true, nullptr, player.x, player.y, player.z, 0.6, 1.8, player.yaw, player.pitch);
        };
        const auto passes = [&](const Mob& m) {
            auto type = sel.types.find(m.species);
            if (type == sel.types.end()) type = sel.types.emplace(m.species, typePasses(sel, std::string(m.species->id))).first;
            return type->second && distancePasses(sel, m.x, m.y, m.z) && optionsPass(sel, false, &m, m.x, m.y, m.z, m.width, m.height, m.yaw, 0.0f);
        };
        const auto ofMob = [](const Mob& m) { return Found{m.id, m.x, m.y, m.z, m.yaw, 0.0f, m.eyeY()}; };  // (mobs keep no pitch)
        if (sel.kind == 'N') {
            if (lowerCase(sel.name) == lowerCase(s.services_.playerName)) out.push_back(player);
            return out;
        }
        const auto ofItem = [](const ItemEntity& e) { return Found{kItem + e.id, e.x, e.y, e.z, e.yaw, e.pitch, e.marker ? e.y : e.y + 0.2125}; };
        const auto itemPasses = [&](const ItemEntity& e) {
            const double size = e.marker ? 0.0 : ItemEntity::kSize;
            return !e.gone() && distancePasses(sel, e.x, e.y, e.z) && optionsPass(sel, false, nullptr, e.x, e.y, e.z, size, size, e.yaw, e.pitch, &e);
        };
        if (sel.kind == 's' && src.mob >= kItem) {
            const ItemEntity* e = items ? itemOf(src.mob) : nullptr;
            if (e != nullptr && typePasses(sel, e->marker ? "marker" : "item") && itemPasses(*e)) out.push_back(ofItem(*e));
            return out;
        }
        if (sel.kind == 's' && src.mob != 0) {
            const Mob* m = s.mobSim_ ? s.mobSim_->find(src.mob) : nullptr;
            if (m != nullptr && !m->dead() && passes(*m)) out.push_back(ofMob(*m));
            return out;
        }
        if (playerPasses()) out.push_back(player);
        if ((sel.kind == 'e' || sel.kind == 'n') && s.mobSim_) {
            for (const Mob& m : s.mobSim_->mobs()) {
                if (!m.dead() && passes(m)) out.push_back(ofMob(m));
            }
        }
        if (items && (sel.kind == 'e' || sel.kind == 'n') && typePasses(sel, "item")) {
            for (const ItemEntity& e : s.itemEntities_.items()) {
                if (itemPasses(e)) out.push_back(ofItem(e));
            }
        }
        if (items && (sel.kind == 'e' || sel.kind == 'n') && !s.markers_.empty() && typePasses(sel, "marker")) {
            for (const ItemEntity& e : s.markers_) {
                if (itemPasses(e)) out.push_back(ofItem(e));
            }
        }
        // sort= (nearest for @p and @n, random for @r, arbitrary for @a and @e unless given)
        const auto sortIt = sel.options.find("sort");
        const std::string sort = sortIt != sel.options.end() ? sortIt->second : sel.kind == 'n' || sel.kind == 'p' ? "nearest" : sel.kind == 'r' ? "random" : "arbitrary";
        const auto o = selectorOrigin(sel);
        const auto d = [&](const Found& f) { return (f.x - o[0]) * (f.x - o[0]) + (f.y - o[1]) * (f.y - o[1]) + (f.z - o[2]) * (f.z - o[2]); };
        if (sort == "nearest") std::stable_sort(out.begin(), out.end(), [&](const Found& a, const Found& b) { return d(a) < d(b); });
        else if (sort == "furthest") std::stable_sort(out.begin(), out.end(), [&](const Found& a, const Found& b) { return d(a) > d(b); });
        else if (sort == "random") {
            for (std::size_t i = out.size(); i > 1; --i) std::swap(out[i - 1], out[s.rng_() % i]);
        }
        const auto limitIt = sel.options.find("limit");
        const std::size_t limit = limitIt != sel.options.end() ? static_cast<std::size_t>(std::max(0, std::atoi(limitIt->second.c_str()))) : sel.kind == 'n' || sel.kind == 'p' || sel.kind == 'r' ? 1 : out.size();
        if (out.size() > limit) out.resize(limit);
        return out;
    }
    // A mob's score holder: its lasting id in the game's UUID form, so its scores outlive a reload.
    [[nodiscard]] static std::string mobHolder(const Mob& m) { return mobScoreHolder(m); }
    // ScoreHolderArgument: * (every holder with a score), a selector, or any name as it is. Empty (and the error said) when none.
    struct Holder {
        std::string name, shown;
    };
    std::vector<Holder> holders(const std::string& text) {
        std::vector<Holder> out;
        if (text == "*") {
            for (const std::string& name : s.scoreboard_.tracked()) out.push_back({name, name});
            if (out.empty()) fail(tr("argument.scoreHolder.empty"));
            return out;
        }
        if (text.empty() || text[0] != '@') return {{text, text}};
        const SelectorPtr read = selector(text);
        const Selector& sel = *read;
        if (!selectorOptionsKnown(sel)) return out;
        for (const Found& e : entities(sel, true)) {
            if (const ItemEntity* i = itemOf(e.mob)) {
                out.push_back({itemHolder(*i), nameOf(e.mob)});
                continue;
            }
            const Mob* m = e.mob != 0 && s.mobSim_ ? s.mobSim_->find(e.mob) : nullptr;
            if (m == nullptr) out.push_back({s.services_.playerName, s.services_.playerName});
            else out.push_back({mobHolder(*m), m->customName.empty() ? tr("entity.minecraft." + std::string(m->species->id)) : m->customName});
        }
        if (out.empty()) fail(tr("argument.entity.notfound.entity"));
        return out;
    }
    // ScoreboardCommand's number format arguments as Scoreboard keeps them: blank, fixed <contents> (a component), styled <style> (a style's
    // colour codes), or nothing (cleared). `component` turns a component's JSON into legacy text.
    template <class F>
    std::string numberFormat(const F& component) {
        if (has("blank")) return "blank";
        if (has("fixed")) return "fixed:" + component(arg("contents"));
        if (!has("styled")) return {};
        std::string inner = arg("style");
        const std::size_t a = inner.find('{'), z = inner.rfind('}');
        inner = a != std::string::npos && z != std::string::npos && z > a ? inner.substr(a + 1, z - a - 1) : std::string();
        while (!inner.empty() && std::isspace(static_cast<unsigned char>(inner.back()))) inner.pop_back();
        const std::string text = component("{\"text\":\"\\u0001\"" + (inner.find_first_not_of(" \t") == std::string::npos ? std::string() : "," + inner) + "}");
        return "styled:" + text.substr(0, text.find('\x01'));
    }
    // ObjectiveArgument: the objective of that name, or null with the game's error said.
    Objective* objectiveNamed(const std::string& name) {
        Objective* o = s.scoreboard_.objective(name);
        if (o == nullptr) fail(tr("arguments.objective.notFound", {name}));
        return o;
    }
    // How high the eyes of whoever runs the command are over its feet (for anchored eyes).
    [[nodiscard]] double eyeHeight(const Source& from) {
        if (from.mob == 0) return s.player_.eyeY() - s.player_.y;
        const Mob* m = s.mobSim_ ? s.mobSim_->find(from.mob) : nullptr;
        return m != nullptr ? m->eyeY() - m->y : 0.0;
    }
    [[nodiscard]] std::array<double, 3> anchorPoint(const Source& from) { return {from.x, from.y + (from.eyes ? eyeHeight(from) : 0.0), from.z}; }

    // ---- positions ----
    struct Pos {
        double x = 0, y = 0, z = 0;
        bool ok = true;
    };
    // Three words: absolute, ~ or ~n (relative to the player). `block`: whole blocks; otherwise the centre of the block for x and z when they are whole numbers.
    Pos position(const std::string& text, bool block) {
        Pos p;
        if (block && elsewhere()) {  // (only the player's own dimension is loaded)
            fail(tr("argument.pos.unloaded"));
            p.ok = false;
            return p;
        }
        std::vector<std::string> words;
        std::size_t start = 0;
        while (start <= text.size()) {
            const std::size_t e = text.find(' ', start);
            words.push_back(text.substr(start, e == std::string::npos ? std::string::npos : e - start));
            if (e == std::string::npos) break;
            start = e + 1;
        }
        if (words.size() != 3) {
            p.ok = false;
            return p;
        }
        const auto local = [](const std::string& w) { return !w.empty() && w[0] == '^'; };
        if (local(words[0]) || local(words[1]) || local(words[2])) {  // LocalCoordinates: ^left ^up ^forwards from the anchor, by the facing
            if (!(local(words[0]) && local(words[1]) && local(words[2]))) {
                fail(tr("argument.pos.mixed"));
                p.ok = false;
                return p;
            }
            const auto n = [](const std::string& w) { return w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0; };
            const std::array<double, 3> at = localToWorld(anchorPoint(src), src.yaw, src.pitch, n(words[0]), n(words[1]), n(words[2]));
            p.x = block ? std::floor(at[0]) : at[0];
            p.y = block ? std::floor(at[1]) : at[1];
            p.z = block ? std::floor(at[2]) : at[2];
            return p;
        }
        const double base[3] = {block ? std::floor(src.x) : src.x, block ? std::floor(src.y) : src.y, block ? std::floor(src.z) : src.z};
        double* out[3] = {&p.x, &p.y, &p.z};
        for (int i = 0; i < 3; ++i) {
            const std::string& w = words[static_cast<std::size_t>(i)];
            if (!w.empty() && w[0] == '~') {
                *out[i] = base[i] + (w.size() > 1 ? std::atof(w.c_str() + 1) : 0.0);
            } else {
                *out[i] = std::atof(w.c_str());
                if (!block && (i == 0 || i == 2) && w.find('.') == std::string::npos) *out[i] += 0.5;
            }
        }
        if (block) {
            p.x = std::floor(p.x);
            p.y = std::floor(p.y);
            p.z = std::floor(p.z);
        }
        return p;
    }

    // ---- blocks ----
    // "oak_stairs[facing=east]{...}" -> a block state; the NBT part is ignored.
    [[nodiscard]] std::optional<Block> blockState(std::string text) const {
        const std::size_t nbt = text.find('{');
        if (nbt != std::string::npos) text.erase(nbt);
        return s.registry_->parse(text);
    }
    // A block predicate for /fill ... replace: an id (any state), an id with properties, or #tag.
    [[nodiscard]] bool matches(Block b, std::string filter) const {
        if (filter.find('{') != std::string::npos) filter.erase(filter.find('{'));  // (the NBT part is not looked at)
        if (filter.empty()) return true;
        if (filter[0] == '#') return s.blockTags_ && s.blockTags_->contains(filter, static_cast<std::size_t>(s.registry_->state(b).block));
        const std::size_t bracket = filter.find('[');
        const std::string id = stripNamespace(filter.substr(0, bracket));
        if (s.registry_->type(b).name != id) return false;
        if (bracket == std::string::npos) return true;
        std::string props = filter.substr(bracket + 1);
        if (!props.empty() && props.back() == ']') props.pop_back();
        std::size_t start = 0;
        while (start < props.size()) {
            std::size_t comma = props.find(',', start);
            if (comma == std::string::npos) comma = props.size();
            const std::string pair = props.substr(start, comma - start);
            start = comma + 1;
            const std::size_t eq = pair.find('=');
            if (eq != std::string::npos && s.registry_->get(b, pair.substr(0, eq)) != pair.substr(eq + 1)) return false;
        }
        return true;
    }

    // ---- the commands ----
    void run();
    void give();
    void lootCommand();
    [[nodiscard]] int playerSlot(const std::string& slotName) const;
    void clear();
    void kill();
    void tagCommand();
    void teamCommand();
    void dataCommand();
    // The data commands' targets: an entity (the player or a mob), a block entity, or a command storage.
    struct DataTarget {
        char kind = 0;  // 'e' 'b' 's'
        int mob = 0;    // (entity: 0 the player)
        std::array<int, 3> pos{};
        std::string id, name;
    };
    std::optional<DataTarget> dataTarget(const std::string& kindWord, const std::string& text);
    NbtTag readData(const DataTarget& t);
    // The same to look at only: a storage as it is, which a pack may keep a lot in and ask every tick; anything else read into `room`.
    // (`path`: what will be asked of it, so that only that is made of an entity)
    NbtTag& lookAt(const DataTarget& t, NbtTag& room, const NbtPath* path = nullptr);
    NbtTag* storageOf(const DataTarget& t);  // a storage's data itself; null: no storage, or nothing was ever put in it
    bool writeData(const DataTarget& t, NbtTag data);
    NbtTag itemNbt(const ItemEntity& e, const NbtTag* only = nullptr);
    NbtTag entityNbt(bool isPlayer, const Mob* m, const NbtTag* only = nullptr);  // (`only`: a compound of the keys wanted)
    void gamemode();
    void teleport();
    void setblock();
    void fillBlocks();
    void gamerule();
    void timeCommand();
    void experience();
    void weatherCommand();
    void randomCommand();
    void rotateCommand();
    void worldBorderCommand();
    void cloneCommand();
    void effectCommand();
    void playSoundCommand();
    void enchantCommand();
    void titleCommand();
    void bossbarCommand();
    void stopSoundCommand();
    void rideCommand();
    std::optional<SoundSource> namedSource() const;
    void damageCommand();
    void difficulty();
    void summon();
    void spawnpoint(bool world);
    void help();
    void itemReplace();
    void messageCommands();
    void locate();
    void locateBiome();
    void place();
    void scoreboardCommand();
    void triggerCommand();
    void execute(const CommandParse& parse, const std::string& text);
    // Commands.performCommand: the text parsed and carried out from `from` (the player when null); `result` and `ok` get what /execute store keeps.
    // `frame`: the function it is a line of.
    static void perform(GameSession& s, const std::string& text, const Source* from, int* result, bool* ok, Frame* frame = nullptr);
    [[nodiscard]] bool elsewhere() const { return src.dimension >= 0 && src.dimension != s.dimension_; }

    // ---- slots (/item, /execute if items) ----
    struct Slots {  // what a slot argument names on one owner
        int mob = 0;  // 0 the player, -1 a block's container
        std::array<int, 3> pos{};
        std::vector<int> list;  // the player's inventory slots (kEnder + n: the ender chest); a container's; a mob's: -1 the main hand, -3 - n armour (head first)
    };
    static constexpr int kEnder = 1000;
    std::optional<std::vector<Slots>> slotsOf(const std::string& target, bool block, const std::string& slots, bool source);
    ItemStack slotItem(const Slots& owner, int slot);
    bool setSlot(const Slots& owner, int slot, const ItemStack& stack);
    void locatePoi();
    void placeMade();

    // ---- game_commands_more.cpp ----
    bool runMore();
    [[nodiscard]] std::string nameOf(int mob);
    std::optional<Found> oneEntity(const std::string& text, bool items = false);
    [[nodiscard]] bool inTag(const std::string& registry, const std::string& tag, const std::string& id);
    [[nodiscard]] bool typeIs(const std::string& wanted, const std::string& type) { return !wanted.empty() && wanted[0] == '#' ? inTag("entity_type", wanted.substr(1), type) : stripNamespace(wanted) == type; }
    static DataPacks& packs(GameSession& s);
    static bool call(GameSession& s, const std::string& id, const NbtTag* arguments, const Source& from, int depth, Frame& out, int& ran, std::string& error);
    void moveEntity(int mob, double x, double y, double z, std::optional<float> yaw, std::optional<float> pitch);
    // ComponentUtils.updateForEntity: a text component with what the world has to say put in (translate, score, selector, nbt), then as legacy text; what is no
    // component as it is.
    nlohmann::json resolved(const nlohmann::json& component, int depth = 0);
    std::string component(const std::string& raw);
    std::shared_ptr<const nlohmann::json> dataArgument(const char* kind, const std::string& text);
    bool placeMatches(const nlohmann::json& predicate, double x, double y, double z);
    bool entityMatches(const nlohmann::json& predicate, int mob);
    bool predicateMet(const nlohmann::json& predicate, int mob, int depth = 0);
    std::optional<double> providerValue(const nlohmann::json& provider, bool integer);
    void returnCommand(const CommandParse& parse, const std::string& text);
    void functionCommand();
    void scheduleCommand();
    void datapackCommand();
    void advancementCommand();
    void recipeCommand();
    void attributeCommand();
    void computeCommand();
    void tickCommand();
    void debugCommand();
    void stopwatchCommand();
    void forceloadCommand();
    void fillBiomeCommand();
    void spreadPlayersCommand();
    void swingCommand();
    void spectateCommand();
    void fetchProfileCommand();
    void postEffectCommand();
    void versionCommand();
    void waypointCommand();
    void dialogCommand();
    [[nodiscard]] std::string withNamespace(const std::string& id) const {
        if (!id.empty() && id[0] == '#') return "#" + withNamespace(id.substr(1));
        return id.find(':') == std::string::npos ? "minecraft:" + id : id;
    }
};

// What the commands have been read into, kept because a data pack runs the same lines every tick (the game reads a function once, when it loads the pack).
// Real Wii, 2026-12-28: reading nine packs' lines anew took 42 ms of every 50 ms tick. Thrown away when the packs are read anew.
struct CommandCache {
    // The new ones, and those from before the new ones were too many: what was not asked for since goes, what runs every tick stays. (Emptied as a whole when
    // it was full, a pack whose macros made new lines had every line of every pack read anew each few seconds.)
    static constexpr std::size_t kMost = 256;
    template <class T>
    struct Kept {
        std::unordered_map<std::string, T> now, before;
    };
    Kept<std::shared_ptr<const CommandParse>> lines;  // read as a game master, as a function's are
    Kept<CommandRunner::SelectorPtr> selectors;
    Kept<std::shared_ptr<const nlohmann::json>> data;  // "<kind>/<id>" of the packs' and the game's data files; null: there is none
    template <class T, class Make>
    static T of(Kept<T>& kept, const std::string& key, const Make& make) {  // (a copy of the pointer: what runs may let go of it)
        if (const auto it = kept.now.find(key); it != kept.now.end()) return it->second;
        const auto old = kept.before.find(key);
        T made = old != kept.before.end() ? old->second : make();
        if (kept.now.size() >= kMost) kept.before = std::move(kept.now), kept.now.clear();
        kept.now.emplace(key, made);
        return made;
    }
    static CommandCache& of(GameSession& s) {
        if (!s.commandCache_) s.commandCache_ = std::make_shared<CommandCache>();
        return *s.commandCache_;
    }
};

inline CommandRunner::SelectorPtr CommandRunner::selector(const std::string& text) const {
    return CommandCache::of(CommandCache::of(s).selectors, text, [&] { return readySelector(text); });
}

}  // namespace falcon
