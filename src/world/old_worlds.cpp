// Items, block entities, entities and the player as older versions wrote them, and the folder of an older world (falcon/world/old_worlds.hpp).

#include "falcon/world/old_worlds.hpp"

#include "falcon/util/log.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/game_entities.hpp"
#include "falcon/world/game_export.hpp"
#include "falcon/world/level_summary.hpp"
#include "falcon/world/old_names.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <vector>

namespace falcon {
namespace fs = std::filesystem;
using Type = NbtTag::Type;

namespace {
std::string plain(const std::string& id) { return id.rfind("minecraft:", 0) == 0 ? id.substr(10) : id; }
std::string full(const std::string& id) { return id.empty() || id.find(':') != std::string::npos ? id : "minecraft:" + id; }
NbtTag num(Type type, std::int64_t v) { return NbtTag::ofInteger(type, v); }
NbtTag i32(std::int64_t v) { return num(Type::Int, v); }
NbtTag flag(bool v) { return NbtTag::ofBool(v); }
NbtTag str(std::string s) { return NbtTag::ofString(std::move(s)); }
NbtTag real(Type type, double v) {
    NbtTag t;
    t.type = type, t.real = v;
    return t;
}
double number(const NbtTag& t) { return t.isInteger() ? static_cast<double>(t.integer) : t.real; }
NbtTag ints(std::vector<std::int64_t> v) {
    NbtTag t;
    t.type = Type::IntArray, t.numbers = std::move(v);
    return t;
}
NbtTag box(std::string key, NbtTag v) { return std::move(NbtTag::compound().put(std::move(key), std::move(v))); }
std::optional<NbtTag> take(NbtTag& t, std::string_view key) {
    for (auto it = t.fields.begin(); it != t.fields.end(); ++it) {
        if (it->first != key) continue;
        std::optional<NbtTag> out(std::move(it->second));
        t.fields.erase(it);
        return out;
    }
    return std::nullopt;
}
void rename(NbtTag& t, std::string_view from, const char* to) {
    if (auto v = take(t, from)) t.put(to, std::move(*v));
}
NbtTag* field(NbtTag& t, std::string_view key) { return const_cast<NbtTag*>(t.get(key)); }

NbtTag uuidOf(std::int64_t most, std::int64_t least) {
    const auto half = [](std::int64_t v, int shift) { return static_cast<std::int64_t>(static_cast<std::int32_t>(static_cast<std::uint64_t>(v) >> shift)); };
    return ints({half(most, 32), half(most, 0), half(least, 32), half(least, 0)});
}
// "<name>Most" and "<name>Least", or the same as text, as `to`.
void uuidTo(NbtTag& t, const std::string& from, const char* to) {
    auto most = take(t, from + "Most"), least = take(t, from + "Least");
    if (most && least && (most->integer != 0 || least->integer != 0)) t.put(to, uuidOf(most->integer, least->integer));
    const NbtTag* text = t.get(from);
    if (text == nullptr || text->type != Type::String) return;
    const auto four = uuidInts(text->text);
    (void)take(t, from);
    if (four != std::array<std::int32_t, 4>{}) t.put(to, ints({four[0], four[1], four[2], four[3]}));
}
// {X, Y, Z} as the three ints they are since 1.21.5.
void cellTo(NbtTag& t, const char* from, const char* to) {
    auto c = take(t, from);
    if (!c) return;
    if (c->type == Type::Compound && c->get("X") != nullptr) t.put(to, ints({c->getInt("X"), c->getInt("Y"), c->getInt("Z")}));
    else if (c->type == Type::IntArray) t.put(to, std::move(*c));
}

NbtTag fromJson(const nlohmann::json& j) {
    if (j.is_string()) return str(j.get<std::string>());
    if (j.is_boolean()) return flag(j.get<bool>());
    if (j.is_number_integer()) return i32(j.get<std::int64_t>());
    if (j.is_number()) return real(Type::Double, j.get<double>());
    if (j.is_array()) {
        std::vector<NbtTag> list;
        for (const auto& e : j) list.push_back(fromJson(e));
        const bool mixed = std::any_of(list.begin(), list.end(), [&](const NbtTag& e) { return e.type != list.front().type; });
        for (NbtTag& e : list)  // (a list holds one kind)
            if (mixed && e.type != Type::Compound) e = e.type == Type::String ? box("text", std::move(e)) : box("", std::move(e));
        return NbtTag::ofList(std::move(list));
    }
    NbtTag out = NbtTag::compound();
    if (!j.is_object()) return out;
    for (const auto& [key, v] : j.items()) {
        if (key == "clickEvent" && v.is_object() && v.contains("action") && v.contains("value")) {
            const std::string action = v["action"].is_string() ? v["action"].get<std::string>() : std::string();
            NbtTag e = box("action", str(action)), value = fromJson(v["value"]);
            if (action == "change_page") value = i32(std::atoi(value.text.c_str()));
            out.put("click_event", std::move(e.put(action == "open_url" ? "url" : action == "change_page" ? "page" : action == "copy_to_clipboard" ? "value" : "command", std::move(value))));
        } else if (key == "hoverEvent") {
            if (v.is_object() && v.value("action", nlohmann::json()) == "show_text")  // (an item or a mob shown on hovering is left out)
                out.put("hover_event", std::move(box("action", str("show_text")).put("value", fromJson(v.contains("contents") ? v["contents"] : v.value("value", nlohmann::json(""))))));
        } else if (!v.is_null()) {
            out.put(key, fromJson(v));
        }
    }
    return out;
}
// A name or a line that was words before 1.13 and JSON after. An empty one is none.
void text(NbtTag& t, const char* key, int version) {
    NbtTag* v = field(t, key);
    if (v == nullptr || v->type != Type::String || version >= kTextInNbt) return;
    if (v->text.empty()) return (void)take(t, key);
    if (version >= kFlattened) *v = textFromJson(v->text);
}

constexpr const char* kColors[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray", "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
const char* color(std::int64_t i) { return kColors[i & 15]; }

std::string effectName(const NbtTag& id) {
    static constexpr const char* kEffects[34] = {"", "speed", "slowness", "haste", "mining_fatigue", "strength", "instant_health", "instant_damage", "jump_boost", "nausea", "regeneration", "resistance",
                                                 "fire_resistance", "water_breathing", "invisibility", "blindness", "night_vision", "hunger", "weakness", "poison", "wither", "health_boost", "absorption",
                                                 "saturation", "glowing", "levitation", "luck", "unluck", "slow_falling", "conduit_power", "dolphins_grace", "bad_omen", "hero_of_the_village", "darkness"};
    if (id.type == Type::String) return full(id.text);
    const std::int64_t n = id.type == Type::Byte ? id.integer & 255 : id.integer;
    return n > 0 && n < 34 ? full(kEffects[n]) : std::string();
}
NbtTag effects(const NbtTag& old) {
    std::vector<NbtTag> out;
    for (NbtTag e : old.items) {
        const NbtTag* id = e.get("Id") != nullptr ? e.get("Id") : e.get("id");
        const std::string name = id != nullptr ? effectName(*id) : std::string();
        if (name.empty()) continue;
        (void)take(e, "Id"), e.put("id", str(name));
        for (const auto& [from, to] : {std::pair{"Amplifier", "amplifier"}, {"Duration", "duration"}, {"Ambient", "ambient"}, {"ShowParticles", "show_particles"}, {"ShowIcon", "show_icon"}}) rename(e, from, to);
        out.push_back(std::move(e));
    }
    return NbtTag::ofList(std::move(out));
}

const char* enchantmentByNumber(std::int64_t id) {
    static constexpr std::pair<int, const char*> kNames[] = {
        {0, "protection"}, {1, "fire_protection"}, {2, "feather_falling"}, {3, "blast_protection"}, {4, "projectile_protection"}, {5, "respiration"}, {6, "aqua_affinity"}, {7, "thorns"}, {8, "depth_strider"},
        {9, "frost_walker"}, {10, "binding_curse"}, {16, "sharpness"}, {17, "smite"}, {18, "bane_of_arthropods"}, {19, "knockback"}, {20, "fire_aspect"}, {21, "looting"}, {22, "sweeping_edge"}, {32, "efficiency"},
        {33, "silk_touch"}, {34, "unbreaking"}, {35, "fortune"}, {48, "power"}, {49, "punch"}, {50, "flame"}, {51, "infinity"}, {61, "luck_of_the_sea"}, {62, "lure"}, {65, "loyalty"}, {66, "impaling"},
        {67, "riptide"}, {68, "channeling"}, {70, "mending"}, {71, "vanishing_curse"}};
    for (const auto& [n, name] : kNames)
        if (n == id) return name;
    return nullptr;
}
NbtTag enchantments(const NbtTag& list) {
    NbtTag out = NbtTag::compound();
    for (const NbtTag& e : list.items) {
        const NbtTag* id = e.get("id");
        if (id == nullptr) continue;
        const char* named = id->isInteger() ? enchantmentByNumber(id->integer) : nullptr;
        std::string name = id->type == Type::String ? plain(id->text) : named != nullptr ? named : "";
        if (name == "sweeping") name = "sweeping_edge";
        const std::int64_t level = std::clamp<std::int64_t>(e.getInt("lvl"), 0, 255);
        if (!name.empty() && level > 0) out.put(full(name), i32(level));
    }
    return out;
}

// "horse.jumpStrength", "generic.maxHealth", "minecraft:generic.max_health" -> "minecraft:max_health"
std::string attribute(const std::string& old) {
    std::string n = plain(old), out;
    for (const char* head : {"generic.", "horse.", "zombie.", "player."})
        if (n.rfind(head, 0) == 0) n = n.substr(std::char_traits<char>::length(head));
    for (const char c : n) {
        if (std::isupper(static_cast<unsigned char>(c)) != 0) out += '_';
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return full(out == "spawn_reinforcements_chance" ? "spawn_reinforcements" : out);
}
std::string idOfUuid(const NbtTag& of) {
    std::vector<std::int64_t> n;
    if (const NbtTag* four = of.get("UUID"); four != nullptr && four->numbers.size() == 4) n = four->numbers.list();
    else n = uuidOf(of.getInt("UUIDMost"), of.getInt("UUIDLeast")).numbers.list();
    char buffer[60];
    const auto u = [&](std::size_t i) { return static_cast<unsigned>(n[i] & 0xFFFFFFFF); };
    std::snprintf(buffer, sizeof buffer, "minecraft:%08x-%04x-%04x-%04x-%04x%08x", u(0), u(1) >> 16, u(1) & 0xFFFF, u(2) >> 16, u(2) & 0xFFFF, u(3));
    return buffer;
}
const char* operation(std::int64_t n) { return n == 1 ? "add_multiplied_base" : n == 2 ? "add_multiplied_total" : "add_value"; }

NbtTag profile(const NbtTag& owner) {
    if (owner.type == Type::String) return box("name", str(owner.text));
    NbtTag out = NbtTag::compound();
    if (const NbtTag* id = owner.get("Id")) {
        if (id->type == Type::IntArray) out.put("id", *id);
        else if (const auto four = uuidInts(id->text); four != std::array<std::int32_t, 4>{}) out.put("id", ints({four[0], four[1], four[2], four[3]}));
    }
    if (const std::string name = owner.getString("Name"); !name.empty()) out.put("name", str(name));
    std::vector<NbtTag> list;
    if (const NbtTag* properties = owner.get("Properties"))
        for (const auto& [name, values] : properties->fields)
            for (const NbtTag& v : values.items) {
                NbtTag p = box("name", str(name));
                p.put("value", str(v.getString("Value")));
                if (v.get("Signature") != nullptr) p.put("signature", str(v.getString("Signature")));
                list.push_back(std::move(p));
            }
    if (!list.empty()) out.put("properties", NbtTag::ofList(std::move(list)));
    return out;
}

NbtTag explosion(const NbtTag& old) {
    static constexpr const char* kShapes[5] = {"small_ball", "large_ball", "star", "creeper", "burst"};
    NbtTag out = box("shape", str(kShapes[std::clamp<std::int64_t>(old.getInt("Type"), 0, 4)]));
    for (const auto& [from, to] : {std::pair{"Colors", "colors"}, {"FadeColors", "fade_colors"}, {"Trail", "has_trail"}, {"Flicker", "has_twinkle"}})
        if (const NbtTag* v = old.get(from)) out.put(to, *v);
    return out;
}
NbtTag beesOf(const NbtTag& old) {
    std::vector<NbtTag> out;
    for (const NbtTag& b : old.items) {
        NbtTag e = NbtTag::compound();
        e.put("entity_data", b.get("EntityData") != nullptr ? *b.get("EntityData") : box("id", str("minecraft:bee")));
        out.push_back(std::move(e.put("min_ticks_in_hive", i32(b.getInt("MinOccupationTicks"))).put("ticks_in_hive", i32(b.getInt("TicksInHive")))));
    }
    return NbtTag::ofList(std::move(out));
}
// A pot's four sherds, a list until 26.4, by the side they are on.
NbtTag sherds(const NbtTag& list) {
    static constexpr const char* kSides[4] = {"back", "left", "right", "front"};
    NbtTag out = NbtTag::compound();
    for (std::size_t i = 0; i < 4 && i < list.items.size(); ++i) out.put(kSides[i], box("id", str(full(list.items[i].text))));
    return out;
}
NbtTag asPages(const NbtTag& list, int version, bool written) {
    std::vector<NbtTag> pages;
    for (const NbtTag& p : list.items) pages.push_back(box("raw", written ? textFromJson(p.text) : p));
    (void)version;
    return NbtTag::ofList(std::move(pages));
}

// What an item had in "tag" until 1.20.5, as components.
NbtTag componentsOf(const std::string& id, NbtTag tag, int version) {
    NbtTag c = NbtTag::compound();
    const auto put = [&](const char* key, NbtTag v) { c.put(std::string("minecraft:") + key, std::move(v)); };
    if (const std::int64_t damage = tag.getInt("Damage"); damage != 0) put("damage", i32(damage));
    if (const std::int64_t cost = tag.getInt("RepairCost"); cost != 0) put("repair_cost", i32(cost));
    if (tag.getBool("Unbreakable")) put("unbreakable", NbtTag::compound());
    if (const auto map = take(tag, "map")) put("map_id", i32(map->integer));
    for (const char* key : {"Damage", "RepairCost", "Unbreakable"}) (void)take(tag, key);
    if (auto display = take(tag, "display")) {
        if (const std::string name = display->getString("Name"); !name.empty()) {
            NbtTag t = version >= kFlattened ? textFromJson(name) : box("text", str(name));
            const bool own = id == "filled_map" && t.type == Type::Compound && t.get("translate") != nullptr;
            put(own ? "item_name" : "custom_name", std::move(t));
        }
        if (const NbtTag* lore = display->get("Lore"); lore != nullptr && !lore->items.empty()) {
            std::vector<NbtTag> lines;
            bool mixed = false;
            for (const NbtTag& l : lore->items) {
                lines.push_back(version >= 1952 ? textFromJson(l.text) : box("text", str(l.text)));  // (1.14)
                mixed = mixed || lines.back().type != lines.front().type;
            }
            for (NbtTag& l : lines)
                if (mixed && l.type == Type::String) l = box("text", std::move(l));
            put("lore", NbtTag::ofList(std::move(lines)));
        }
        if (const NbtTag* dyed = display->get("color")) put("dyed_color", i32(dyed->integer));
        if (const NbtTag* dyed = display->get("MapColor")) put("map_color", i32(dyed->integer));
    }
    for (const char* key : {"ench", "Enchantments"})
        if (const auto list = take(tag, key))
            if (NbtTag all = enchantments(*list); !all.fields.empty()) put("enchantments", std::move(all));
    if (const auto list = take(tag, "StoredEnchantments")) put("stored_enchantments", enchantments(*list));
    {
        const auto potion = take(tag, "Potion"), tint = take(tag, "CustomPotionColor");
        auto more = take(tag, "CustomPotionEffects");
        if (!more) more = take(tag, "custom_potion_effects");
        NbtTag all = NbtTag::compound();
        if (potion && potion->text != "minecraft:empty") all.put("potion", str(full(potion->text)));
        if (tint) all.put("custom_color", i32(tint->integer));
        if (more) all.put("custom_effects", effects(*more));
        if (!all.fields.empty()) put("potion_contents", std::move(all));
    }
    if (const auto model = take(tag, "CustomModelData")) put("custom_model_data", box("floats", NbtTag::ofList({real(Type::Float, static_cast<double>(model->integer))})));
    if (const auto trim = take(tag, "Trim")) put("trim", *trim);
    if (const auto horn = take(tag, "instrument")) put("instrument", *horn);
    if (const auto known = take(tag, "Recipes")) put("recipes", *known);
    if (auto stew = take(tag, "effects")) put("suspicious_stew_effects", std::move(*stew));
    if (const auto old = take(tag, "Effects")) {
        std::vector<NbtTag> list;
        for (const NbtTag& e : old->items)
            if (const NbtTag* effect = e.get("EffectId")) list.push_back(std::move(box("id", str(effectName(*effect))).put("duration", i32(e.getInt("EffectDuration", 160)))));
        put("suspicious_stew_effects", NbtTag::ofList(std::move(list)));
    }
    const auto within = [&](const char* key, const char* to) {
        auto list = take(tag, key);
        if (!list) return;
        std::erase_if(list->items, [](const NbtTag& i) { return i.getString("id").empty() && i.getInt("id") == 0; });
        for (NbtTag& i : list->items) upgradeItem(i, version);
        if (!list->items.empty()) put(to, std::move(*list));
    };
    if (id == "bundle") within("Items", "bundle_contents");
    if (id == "crossbow") within("ChargedProjectiles", "charged_projectiles"), (void)take(tag, "Charged");
    if (const auto rocket = take(tag, "Fireworks")) {
        std::vector<NbtTag> list;
        if (const NbtTag* all = rocket->get("Explosions"))
            for (const NbtTag& e : all->items) list.push_back(explosion(e));
        put("fireworks", std::move(box("explosions", NbtTag::ofList(std::move(list))).put("flight_duration", num(Type::Byte, rocket->getInt("Flight")))));
    }
    if (const auto star = take(tag, "Explosion")) put("firework_explosion", explosion(*star));
    if (const auto owner = take(tag, "SkullOwner")) put("profile", profile(*owner));
    if (id == "written_book" || id == "writable_book") {
        const bool written = id == "written_book";
        const auto pages = take(tag, "pages"), title = take(tag, "title"), author = take(tag, "author"), copies = take(tag, "generation"), resolved = take(tag, "resolved");
        NbtTag book = NbtTag::compound();
        if (pages) book.put("pages", asPages(*pages, version, written));
        if (written) {
            book.put("title", box("raw", str(title ? title->text : std::string()))).put("author", str(author ? author->text : std::string()));
            if (copies) book.put("generation", i32(copies->integer));
            if (resolved) book.put("resolved", *resolved);
        }
        if (written || pages) put(written ? "written_book_content" : "writable_book_content", std::move(book));
    }
    if (const auto at = take(tag, "LodestonePos")) {
        NbtTag to = NbtTag::compound();
        to.put("target", std::move(box("pos", ints({at->getInt("X"), at->getInt("Y"), at->getInt("Z")})).put("dimension", str(tag.getString("LodestoneDimension", "minecraft:overworld")))));
        if (tag.get("LodestoneTracked") != nullptr && !tag.getBool("LodestoneTracked")) to.put("tracked", flag(false));
        put("lodestone_tracker", std::move(to));
    }
    (void)take(tag, "LodestoneDimension"), (void)take(tag, "LodestoneTracked");
    if (const auto list = take(tag, "AttributeModifiers")) {
        std::vector<NbtTag> all;
        for (const NbtTag& m : list->items) {
            NbtTag e = box("type", str(attribute(m.getString("AttributeName"))));
            e.put("id", str(idOfUuid(m))).put("amount", real(Type::Double, m.getDouble("Amount"))).put("operation", str(operation(m.getInt("Operation"))));
            if (const std::string slot = m.getString("Slot"); !slot.empty()) e.put("slot", str(slot));
            all.push_back(std::move(e));
        }
        put("attribute_modifiers", NbtTag::ofList(std::move(all)));
    }
    for (const auto& [from, to] : {std::pair{"CanDestroy", "can_break"}, {"CanPlaceOn", "can_place_on"}})
        if (const auto list = take(tag, from)) {
            std::vector<NbtTag> all;
            for (const NbtTag& b : list->items) all.push_back(box("blocks", str(full(b.text))));
            if (!all.empty()) put(to, NbtTag::ofList(std::move(all)));
        }
    if (const auto marks = take(tag, "Decorations")) {
        NbtTag all = NbtTag::compound();
        for (const NbtTag& m : marks->items) {
            const std::int64_t type = m.getInt("type");
            const std::string what = type == 26 ? "red_x" : type == 8 ? "mansion" : type == 9 ? "monument" : "target_x";
            all.put(m.getString("id"), std::move(box("type", str("minecraft:" + what)).put("x", real(Type::Double, m.getDouble("x"))).put("z", real(Type::Double, m.getDouble("z"))).put("rotation", real(Type::Float, m.getDouble("rot")))));
        }
        put("map_decorations", std::move(all));
    }
    if (auto held = take(tag, "BlockEntityTag"); held && held->type == Type::Compound) {
        NbtTag e = std::move(*held);
        if (auto items = take(e, "Items")) {
            std::vector<NbtTag> all;
            for (NbtTag& i : items->items) {
                const std::int64_t slot = i.getInt("Slot");
                (void)take(i, "Slot"), upgradeItem(i, version);
                all.push_back(std::move(box("slot", i32(slot)).put("item", std::move(i))));
            }
            if (!all.empty()) put("container", NbtTag::ofList(std::move(all)));
        }
        if (const auto table = take(e, "LootTable")) {
            NbtTag loot = box("loot_table", *table);
            if (const auto seed = take(e, "LootTableSeed")) loot.put("seed", *seed);
            put("container_loot", std::move(loot));
        }
        if (id == "shield" || id.ends_with("_banner")) {
            const NbtTag* base = e.get("Base");
            if (id == "shield" && base != nullptr) put("base_color", str(color(version < kFlattened ? 15 - base->integer : base->integer)));
            (void)take(e, "Base"), (void)take(e, "id");
            upgradeBlockEntity(e, version);
            if (auto patterns = take(e, "patterns"); patterns && !patterns->items.empty()) put("banner_patterns", std::move(*patterns));
        } else {
            upgradeBlockEntity(e, version);
        }
        if (auto bees = take(e, "bees")) put("bees", std::move(*bees));
        if (auto parts = take(e, "sherds")) put("pot_decorations", std::move(*parts));
        if (auto lock = take(e, "lock")) put("lock", std::move(*lock));
        if (const NbtTag* own = e.get("id"); e.fields.size() > (own != nullptr ? 1u : 0u)) {
            if (own == nullptr)
                if (const std::string kind = gameBlockEntityId(id); !kind.empty()) e.put("id", str(kind));
            if (e.get("id") != nullptr) put("block_entity_data", std::move(e));
        }
    }
    if (auto state = take(tag, "BlockStateTag")) put("block_state", std::move(*state));
    if (auto e = take(tag, "EntityTag"); e && e->type == Type::Compound) {
        if (e->get("id") == nullptr) {
            const std::string of = id.ends_with("_spawn_egg") ? id.substr(0, id.size() - 10) : id == "armor_stand" || id == "item_frame" || id == "glow_item_frame" || id == "painting" ? id : std::string();
            if (!of.empty()) e->put("id", str(full(of)));
        }
        upgradeEntity(*e, version);
        if (e->get("id") != nullptr) put("entity_data", std::move(*e));
    }
    if (id.ends_with("_bucket") && id != "water_bucket") {  // (a fish, an axolotl or a tadpole in it)
        NbtTag in = NbtTag::compound();
        if (const auto kind = take(tag, "BucketVariantTag")) {
            static constexpr const char* kShapes[2][6] = {{"kob", "sunstreak", "snooper", "dasher", "brinely", "spotty"}, {"flopper", "stripey", "glitter", "blockfish", "betty", "clayfish"}};
            const std::int64_t v = kind->integer;
            put("tropical_fish/pattern", str(kShapes[v & 1][std::clamp<std::int64_t>(v >> 8 & 255, 0, 5)]));
            put("tropical_fish/base_color", str(color(v >> 16 & 255))), put("tropical_fish/pattern_color", str(color(v >> 24 & 255)));
        }
        if (id == "axolotl_bucket")
            if (const auto kind = take(tag, "Variant")) {
                static constexpr const char* kKinds[5] = {"lucy", "wild", "gold", "cyan", "blue"};
                put("axolotl/variant", str(kKinds[std::clamp<std::int64_t>(kind->integer, 0, 4)]));
            }
        for (const char* key : {"NoAI", "Silent", "NoGravity", "Glowing", "Invulnerable", "Health", "Age", "HuntingCooldown"})
            if (auto v = take(tag, key)) in.put(key, std::move(*v));
        if (!in.fields.empty()) put("bucket_entity_data", std::move(in));
    }
    if (const auto hide = take(tag, "HideFlags")) {
        std::vector<NbtTag> hidden;
        static constexpr std::pair<int, const char*> kBits[] = {{1, "enchantments"}, {2, "attribute_modifiers"}, {4, "unbreakable"}, {8, "can_break"}, {16, "can_place_on"}, {64, "dyed_color"}, {128, "trim"}};
        for (const auto& [bit, what] : kBits)
            if ((hide->integer & bit) != 0 && c.get(full(what)) != nullptr) hidden.push_back(str(full(what)));
        if (!hidden.empty()) put("tooltip_display", std::move(box("hide_tooltip", flag(false)).put("hidden_components", NbtTag::ofList(std::move(hidden)))));
    }
    if (!tag.fields.empty()) put("custom_data", std::move(tag));
    return c;
}

// Components as 1.20.5 to 26.3 wrote them.
void upgradeComponents(NbtTag& c, int version) {
    std::vector<NbtTag> hidden;
    const auto hides = [&](const std::string& name, NbtTag& v) {
        if (const auto shown = take(v, "show_in_tooltip"); shown && shown->integer == 0) hidden.push_back(str(name));
    };
    bool all = false;
    NbtTag out = NbtTag::compound();
    for (auto& [name, v] : c.fields) {
        const std::string n = plain(name);
        if (n == "custom_name" || n == "item_name") {
            if (v.type == Type::String && version < kTextInNbt) v = textFromJson(v.text);
        } else if (n == "lore" && version < kTextInNbt) {
            bool mixed = false;
            for (NbtTag& l : v.items) l = textFromJson(l.text), mixed = mixed || l.type != v.items.front().type;
            for (NbtTag& l : v.items)
                if (mixed && l.type == Type::String) l = box("text", std::move(l));
        } else if (n == "written_book_content" && version < kTextInNbt) {
            if (NbtTag* pages = field(v, "pages"))
                for (NbtTag& p : pages->items) {
                    if (p.type == Type::String) p = box("raw", std::move(p));
                    for (auto& [key, page] : p.fields)
                        if (page.type == Type::String) page = textFromJson(page.text);
                }
        } else if (n == "enchantments" || n == "stored_enchantments") {
            hides(name, v);
            if (auto levels = take(v, "levels")) v = std::move(*levels);
        } else if (n == "dyed_color") {
            hides(name, v);
            if (const auto rgb = take(v, "rgb")) v = i32(rgb->integer);
        } else if (n == "attribute_modifiers") {
            hides(name, v);
            if (auto list = take(v, "modifiers")) v = std::move(*list);
            for (NbtTag& m : v.items) m.put("type", str(attribute(m.getString("type"))));
        } else if (n == "can_break" || n == "can_place_on") {
            hides(name, v);
            if (auto list = take(v, "predicates")) v = std::move(*list);
            else if (v.type == Type::Compound) v = NbtTag::ofList({NbtTag(v)});
        } else if (n == "trim" || n == "unbreakable" || n == "jukebox_playable") {
            hides(name, v);
        } else if (n == "hide_tooltip") {
            all = true;
            continue;
        } else if (n == "hide_additional_tooltip") {
            continue;
        } else if (n == "fire_resistant") {
            out.put("minecraft:damage_resistant", box("types", str("#minecraft:is_fire")));
            continue;
        } else if (n == "custom_model_data" && v.isInteger()) {
            v = box("floats", NbtTag::ofList({real(Type::Float, static_cast<double>(v.integer))}));
        } else if (n == "pot_decorations" && v.type == Type::List) {
            v = sherds(v);
        } else if (n == "lock" && v.type == Type::String) {
            v = box("components", box("minecraft:custom_name", str(nlohmann::json(v.text).dump())));
        } else if (n == "swing_animation") {
            out.put("minecraft:attack_animation", v).put("minecraft:interact_animation", std::move(v));
            continue;
        } else if (n == "container") {
            for (NbtTag& e : v.items)
                if (NbtTag* i = field(e, "item")) upgradeItem(*i, version);
        } else if (n == "bundle_contents" || n == "charged_projectiles") {
            for (NbtTag& i : v.items) upgradeItem(i, version);
        } else if (n == "block_entity_data") {
            upgradeBlockEntity(v, version);
        } else if (n == "entity_data") {
            upgradeEntity(v, version);
        } else if (n == "food" && version < 4056 && c.get("minecraft:consumable") == nullptr) {  // (1.21.2: how it is eaten went apart)
            NbtTag eaten = box("consume_seconds", real(Type::Float, v.getDouble("eat_seconds", 1.6)));
            std::vector<NbtTag> does;
            if (const NbtTag* list = v.get("effects"))
                for (const NbtTag& one : list->items)
                    if (const NbtTag* fx = one.get("effect")) does.push_back(std::move(box("type", str("minecraft:apply_effects")).put("effects", NbtTag::ofList({NbtTag(*fx)})).put("probability", real(Type::Float, one.getDouble("probability", 1)))));
            if (!does.empty()) eaten.put("on_consume_effects", NbtTag::ofList(std::move(does)));
            out.put("minecraft:consumable", std::move(eaten));
            if (NbtTag* rest = field(v, "using_converts_to")) upgradeItem(*rest, version), out.put("minecraft:use_remainder", *rest);
            for (const char* key : {"eat_seconds", "effects", "using_converts_to"}) (void)take(v, key);
        }
        out.put(full(name), std::move(v));
    }
    if (all || !hidden.empty()) out.put("minecraft:tooltip_display", std::move(box("hide_tooltip", flag(all)).put("hidden_components", NbtTag::ofList(std::move(hidden)))));
    c = std::move(out);
}

// Whether an item of before 1.13 wore out: another's Damage said which kind it was, and is nothing to it now.
bool wears(const std::string& id) {
    for (const char* tail : {"_axe", "_boots", "_chestplate", "_helmet", "_hoe", "_leggings", "_pickaxe", "_shovel", "_sword"})
        if (id.ends_with(tail)) return true;
    return id == "bow" || id == "elytra" || id == "fishing_rod" || id == "flint_and_steel" || id == "shears" || id == "shield" || id == "carrot_on_a_stick";
}
std::string currentItem(const std::string& id, int version) {
    if (id == "grass" && version < 3692) return "short_grass";
    if (id == "grass_path") return "dirt_path";
    if (id == "chain" && version < 4547) return "iron_chain";
    if (id == "scute") return "turtle_scute";
    if (id == "zombie_pigman_spawn_egg") return "zombified_piglin_spawn_egg";
    if (version < 1952) {  // (1.14)
        if (id == "sign") return "oak_sign";
        if (id == "stone_slab") return "smooth_stone_slab";
        if (id == "cactus_green") return "green_dye";
        if (id == "rose_red") return "red_dye";
        if (id == "dandelion_yellow") return "yellow_dye";
    }
    return id;
}

std::string currentEntity(const std::string& given) {
    static constexpr std::pair<const char*, const char*> kFirst[] = {  // (1.2 to 1.10)
        {"Item", "item"}, {"XPOrb", "experience_orb"}, {"EntityHorse", "horse"}, {"Ozelot", "ocelot"}, {"PigZombie", "zombified_piglin"}, {"LavaSlime", "magma_cube"}, {"MushroomCow", "mooshroom"},
        {"SnowMan", "snow_golem"}, {"VillagerGolem", "iron_golem"}, {"WitherBoss", "wither"}, {"MinecartRideable", "minecart"}, {"MinecartChest", "chest_minecart"}, {"MinecartFurnace", "furnace_minecart"},
        {"MinecartTNT", "tnt_minecart"}, {"MinecartHopper", "hopper_minecart"}, {"MinecartSpawner", "spawner_minecart"}, {"MinecartCommandBlock", "command_block_minecart"}, {"FallingSand", "falling_block"},
        {"PrimedTnt", "tnt"}, {"EnderCrystal", "end_crystal"}, {"LeashKnot", "leash_knot"}, {"FireworksRocketEntity", "firework_rocket"}, {"ThrownEnderpearl", "ender_pearl"}, {"ThrownEgg", "egg"},
        {"ThrownPotion", "splash_potion"}, {"ThrownExpBottle", "experience_bottle"}, {"EyeOfEnderSignal", "eye_of_ender"}, {"Minecart", "minecart"},
        // 1.11 to 1.12, and since
        {"xp_orb", "experience_orb"}, {"xp_bottle", "experience_bottle"}, {"zombie_pigman", "zombified_piglin"}, {"snowman", "snow_golem"}, {"villager_golem", "iron_golem"},
        {"commandblock_minecart", "command_block_minecart"}, {"ender_crystal", "end_crystal"}, {"fireworks_rocket", "firework_rocket"}, {"eye_of_ender_signal", "eye_of_ender"},
        {"evocation_illager", "evoker"}, {"evocation_fangs", "evoker_fangs"}, {"vindication_illager", "vindicator"}, {"illusion_illager", "illusioner"}, {"illager_beast", "ravager"}, {"potion", "splash_potion"}};
    const std::string id = plain(given);
    for (const auto& [old, now] : kFirst)
        if (id == old) return now;
    std::string out;
    for (const char c : id) {  // "CaveSpider" -> "cave_spider"
        const bool big = std::isupper(static_cast<unsigned char>(c)) != 0;
        if (big && !out.empty()) out += '_';
        out += static_cast<char>(big ? std::tolower(static_cast<unsigned char>(c)) : c);
    }
    return out;
}

void upgradeSpawner(NbtTag& t, int version) {
    if (const auto id = take(t, "EntityId"); id && t.get("SpawnData") == nullptr) t.put("SpawnData", box("id", *id));
    const auto mob = [&](NbtTag& data) {
        if (data.get("entity") == nullptr) data = box("entity", NbtTag(data));
        if (NbtTag* e = field(data, "entity"); e != nullptr && !e->fields.empty()) upgradeEntity(*e, version);
    };
    if (NbtTag* data = field(t, "SpawnData")) mob(*data);
    if (NbtTag* list = field(t, "SpawnPotentials"))
        for (NbtTag& p : list->items) {
            if (auto e = take(p, "Entity")) p.put("data", box("entity", std::move(*e))), p.put("weight", i32(p.getInt("Weight", 1))), (void)take(p, "Weight");
            else if (auto type = take(p, "Type")) p.put("data", box("entity", box("id", *type))), p.put("weight", i32(p.getInt("Weight", 1))), (void)take(p, "Weight"), (void)take(p, "Properties");
            if (NbtTag* data = field(p, "data")) mob(*data);
        }
}
void upgradeItems(NbtTag& t, const char* key, int version) {
    NbtTag* list = field(t, key);
    for (std::size_t i = 0; list != nullptr && i < list->items.size(); ++i) upgradeItem(list->items[i], version);
}
void upgradeAttributes(NbtTag& t) {
    auto old = take(t, "Attributes");
    if (!old) {
        if (NbtTag* list = field(t, "attributes"))
            for (NbtTag& a : list->items) a.put("id", str(attribute(a.getString("id"))));
        return;
    }
    std::vector<NbtTag> out;
    for (const NbtTag& a : old->items) {
        NbtTag e = box("id", str(attribute(a.getString("Name"))));
        e.put("base", real(Type::Double, a.getDouble("Base")));
        std::vector<NbtTag> all;
        if (const NbtTag* m = a.get("Modifiers"))
            for (const NbtTag& one : m->items)
                all.push_back(std::move(box("id", str(idOfUuid(one))).put("amount", real(Type::Double, one.getDouble("Amount"))).put("operation", str(operation(one.getInt("Operation"))))));
        if (!all.empty()) e.put("modifiers", NbtTag::ofList(std::move(all)));
        out.push_back(std::move(e));
    }
    t.put("attributes", NbtTag::ofList(std::move(out)));
}
void upgradeVillager(NbtTag& t, int version) {
    if (const auto job = take(t, "Profession"); job && t.get("VillagerData") == nullptr) {
        const std::int64_t career = t.getInt("Career");
        const std::string name = job->integer == 0   ? (career == 2 ? "fisherman" : career == 3 ? "shepherd" : career == 4 ? "fletcher" : "farmer")
                                 : job->integer == 1 ? (career == 2 ? "cartographer" : "librarian")
                                 : job->integer == 2 ? "cleric"
                                 : job->integer == 3 ? (career == 2 ? "weaponsmith" : career == 3 ? "toolsmith" : "armorer")
                                 : job->integer == 4 ? (career == 2 ? "leatherworker" : "butcher")
                                 : job->integer == 5 ? "nitwit"
                                                     : "none";
        const std::int64_t level = std::clamp<std::int64_t>(t.getInt("CareerLevel", 1), 1, 5);
        static constexpr int kXp[5] = {0, 10, 50, 100, 150};
        t.put("VillagerData", std::move(box("type", str("minecraft:plains")).put("profession", str(full(name))).put("level", i32(level))));
        if (t.get("Xp") == nullptr) t.put("Xp", i32(kXp[level - 1]));
    }
    t.put("VillagerDataFinalized", flag(true));
    for (const char* key : {"Career", "CareerLevel", "Riches", "Willing"}) (void)take(t, key);
    if (NbtTag* offers = field(t, "Offers"))
        if (NbtTag* list = field(*offers, "Recipes"))
            for (NbtTag& o : list->items)
                for (const char* key : {"buy", "buyB", "sell"})
                    if (NbtTag* item = field(o, key)) {
                        if (plain(item->getString("id")) == "air" || item->getString("id").empty()) (void)take(o, key);
                        else upgradeItem(*item, version);
                    }
}
// Where a mob's gear was, before 1.21.5.
void upgradeGear(NbtTag& t, int version) {
    NbtTag gear = t.get("equipment") != nullptr ? *t.get("equipment") : NbtTag::compound(), chances = t.get("drop_chances") != nullptr ? *t.get("drop_chances") : NbtTag::compound();
    const auto wear = [&](const char* where, NbtTag item, double chance) {
        if (item.type != Type::Compound || (item.getString("id").empty() && item.getInt("id") == 0) || plain(item.getString("id")) == "air") return;
        upgradeItem(item, version);
        gear.put(where, std::move(item));
        if (std::abs(chance - 0.085) > 0.0005) chances.put(where, real(Type::Float, chance));
    };
    static constexpr const char* kWorn[4] = {"feet", "legs", "chest", "head"};
    static constexpr const char* kHeld[2] = {"mainhand", "offhand"};
    const auto of = [](const std::optional<NbtTag>& list, std::size_t i) { return list && i < list->items.size() ? number(list->items[i]) : 0.085; };
    if (auto five = take(t, "Equipment")) {  // (before 1.9: the hand, then the feet up)
        const auto odds = take(t, "DropChances");
        for (std::size_t i = 0; i < five->items.size() && i < 5; ++i) wear(i == 0 ? "mainhand" : kWorn[i - 1], five->items[i], of(odds, i));
    }
    const auto worn = take(t, "ArmorItems"), held = take(t, "HandItems"), wornOdds = take(t, "ArmorDropChances"), heldOdds = take(t, "HandDropChances");
    for (std::size_t i = 0; worn && i < worn->items.size() && i < 4; ++i) wear(kWorn[i], worn->items[i], of(wornOdds, i));
    for (std::size_t i = 0; held && i < held->items.size() && i < 2; ++i) wear(kHeld[i], held->items[i], of(heldOdds, i));
    for (const char* key : {"ArmorItem", "DecorItem", "body_armor_item"})
        if (auto item = take(t, key)) wear("body", std::move(*item), 2.0);
    if (auto item = take(t, "SaddleItem")) wear("saddle", std::move(*item), 2.0);
    if (const auto old = take(t, "Saddle"); old && old->integer != 0) wear("saddle", std::move(box("id", str("minecraft:saddle")).put("count", i32(1))), 2.0);
    (void)take(t, "body_armor_drop_chance");
    if (!gear.fields.empty()) t.put("equipment", std::move(gear));
    if (!chances.fields.empty()) t.put("drop_chances", std::move(chances));
}
}  // namespace

NbtTag textFromJson(const std::string& json) {
    if (json.empty()) return str("");
    const char first = json.front();
    if (first != '{' && first != '[' && first != '"') return json == "null" ? str("") : box("text", str(json));
    const auto parsed = nlohmann::json::parse(json, nullptr, false);
    return parsed.is_discarded() ? box("text", str(json)) : fromJson(parsed);
}

void upgradeItem(NbtTag& item, int version) {
    if (item.type != Type::Compound || version >= kCurrentDataVersion) return;
    const NbtTag* was = item.get("id");
    if (was == nullptr) return;
    std::string id = was->isInteger() ? std::to_string(was->integer) : plain(was->text);
    if (id == "air" || id == "0") return;
    if (version < kItemComponents) {
        NbtTag tag = take(item, "tag").value_or(NbtTag::compound());
        if (version < kFlattened) {
            int damage = static_cast<int>(take(item, "Damage").value_or(NbtTag()).integer);
            const bool potion = id == "potion" || id == "373", egg = id == "spawn_egg" || id == "383", map = id == "filled_map" || id == "358";
            if ((id == "bed" || id == "355") && version < 1125) damage = 14;  // (they were all red before 1.12)
            id = plain(flatItem(id, damage));
            if (id == "purple_shulker_box") id = "shulker_box";  // (the plain one was called that)
            if (potion && damage != 0) {  // (before 1.9 the number was the brew)
                static constexpr const char* kBrews[16] = {"water", "regeneration", "swiftness", "fire_resistance", "poison", "healing", "night_vision", "water", "weakness", "strength", "slowness", "leaping",
                                                           "harming", "water_breathing", "invisibility", "water"};
                const int kind = damage & 15;
                const std::string base = kBrews[kind];
                const auto among = [&](std::initializer_list<int> all) { return std::find(all.begin(), all.end(), kind) != all.end(); };
                const bool stronger = (damage & 32) != 0 && among({1, 2, 4, 5, 9, 11, 12}), longer = (damage & 64) != 0 && among({1, 2, 3, 4, 6, 8, 9, 10, 11, 13, 14});
                const bool strong = stronger && !longer, slow = longer && !stronger;
                if (tag.get("Potion") == nullptr) tag.put("Potion", str("minecraft:" + (damage == 16 ? "awkward" : base == "water" ? (kind != 0 ? "water" : (damage & 32) != 0 ? "thick" : (damage & 64) != 0 ? "mundane" : "water") : (strong ? "strong_" : slow ? "long_" : "") + base)));
                if ((damage & 16384) != 0) id = "splash_potion";
                damage = 0;
            }
            if (egg) {
                static constexpr std::pair<int, const char*> kMobs[] = {
                    {4, "elder_guardian"}, {5, "wither_skeleton"}, {6, "stray"}, {23, "husk"}, {27, "zombie_villager"}, {28, "skeleton_horse"}, {29, "zombie_horse"}, {31, "donkey"}, {32, "mule"}, {34, "evoker"},
                    {35, "vex"}, {36, "vindicator"}, {50, "creeper"}, {51, "skeleton"}, {52, "spider"}, {54, "zombie"}, {55, "slime"}, {56, "ghast"}, {57, "zombified_piglin"}, {58, "enderman"}, {59, "cave_spider"},
                    {60, "silverfish"}, {61, "blaze"}, {62, "magma_cube"}, {65, "bat"}, {66, "witch"}, {67, "endermite"}, {68, "guardian"}, {69, "shulker"}, {90, "pig"}, {91, "sheep"}, {92, "cow"}, {93, "chicken"},
                    {94, "squid"}, {95, "wolf"}, {96, "mooshroom"}, {98, "ocelot"}, {100, "horse"}, {101, "rabbit"}, {102, "polar_bear"}, {103, "llama"}, {105, "parrot"}, {120, "villager"}};
                std::string of;
                if (const NbtTag* e = tag.get("EntityTag")) of = currentEntity(e->getString("id"));
                for (const auto& [n, name] : kMobs)
                    if (of.empty() && n == damage) of = name;
                id = (of.empty() ? std::string("pig") : of) + "_spawn_egg";
                damage = 0;
            }
            if (map) tag.put("map", i32(damage)), damage = 0;
            if (damage != 0 && wears(id) && tag.get("Damage") == nullptr) tag.put("Damage", i32(damage));
        } else {
            id = currentItem(id, version);
        }
        const std::int64_t count = item.getInt("Count", item.getInt("count", 1));
        (void)take(item, "Count");
        item.put("count", i32(count));
        if (id == "potion" && tag.getString("Potion").empty() && version < 169) tag.put("Potion", str("minecraft:water"));
        if (!tag.fields.empty())
            if (NbtTag c = componentsOf(id, std::move(tag), version); !c.fields.empty()) item.put("components", std::move(c));
    } else {
        id = currentItem(id, version);
        if (NbtTag* c = field(item, "components")) upgradeComponents(*c, version);
    }
    // An explorer map is an item of its own since 26.
    if (const NbtTag* c = id == "filled_map" ? item.get("components") : nullptr)
        if (const NbtTag* marks = c->get("minecraft:map_decorations"))
            for (const auto& [mark, m] : marks->fields) {
                static constexpr std::pair<const char*, const char*> kMaps[] = {
                    {"red_x", "buried_treasure"}, {"mansion", "woodland_mansion"}, {"monument", "ocean_monument"}, {"trial_chambers", "buried_trial_chambers"}, {"swamp_hut", "swamp_hut"}, {"jungle_temple", "jungle_pyramid"},
                    {"village_plains", "plains_village"}, {"village_savanna", "savanna_village"}, {"village_taiga", "taiga_village"}, {"village_desert", "desert_village"}, {"village_snowy", "snowy_village"}};
                for (const auto& [type, map] : kMaps)
                    if (id == "filled_map" && plain(m.getString("type")) == type) id = std::string(map) + "_map";
            }
    if (id != "filled_map" && id.ends_with("_map"))
        if (NbtTag* c = field(item, "components")) (void)take(*c, "minecraft:item_name");
    item.put("id", str(full(id)));
}

void upgradeBlockEntity(NbtTag& e, int version) {
    if (e.type != Type::Compound || version >= kCurrentDataVersion) return;
    if (version < kFlattened && e.get("CustomName") != nullptr) {  // (words, no JSON)
        const std::string name = e.getString("CustomName");
        (void)take(e, "CustomName");
        if (!name.empty()) e.put("CustomName", box("text", str(name)));
    }
    text(e, "CustomName", version);
    upgradeItems(e, "Items", version);
    if (const auto disc = take(e, "Record"); disc && disc->integer > 0 && e.get("RecordItem") == nullptr) e.put("RecordItem", std::move(box("id", str(std::to_string(disc->integer))).put("Count", num(Type::Byte, 1))));
    for (const char* key : {"RecordItem", "Book", "item"})
        if (NbtTag* i = field(e, key)) upgradeItem(*i, version);
    if (version < kFlattened)  // (a banner's colours counted from the other end)
        for (const char* key : {"Patterns"})
            if (NbtTag* list = field(e, key))
                for (NbtTag& p : list->items) p.put("Color", i32(15 - p.getInt("Color")));
    if (const auto moved = take(e, "blockId")) {
        const std::string block = flatBlock(static_cast<int>(moved->integer), static_cast<int>(e.getInt("blockData")));
        e.put("blockState", box("id", str(full(block.substr(0, block.find('['))))));
    }
    upgradeBlockEntity(e);
    for (const char* side : {"front_text", "back_text"}) {
        NbtTag* face = field(e, side);
        if (face == nullptr || version >= kTextInNbt) continue;
        for (const char* key : {"messages", "filtered_messages"})
            if (NbtTag* lines = field(*face, key)) {
                bool mixed = false;
                for (NbtTag& l : lines->items) {
                    if (l.type == Type::String) l = textFromJson(l.text);
                    if (l.type == Type::Compound && l.fields.size() == 1 && l.fields[0].first == "text") l = NbtTag(l.fields[0].second);
                    mixed = mixed || l.type != lines->items.front().type;
                }
                for (NbtTag& l : lines->items)
                    if (mixed && l.type == Type::String) l = box("text", std::move(l));
            }
    }
    if (const auto burns = take(e, "BurnTime")) e.put("lit_time_remaining", *burns).put("lit_total_time", *burns);
    rename(e, "CookTime", "cooking_time_spent"), rename(e, "CookTimeTotal", "cooking_total_time");
    for (const auto& [from, to] : {std::pair{"Primary", "primary_effect"}, {"Secondary", "secondary_effect"}})
        if (const auto power = take(e, from))
            if (const std::string name = effectName(*power); !name.empty()) e.put(to, str(name));
    if (const auto lock = take(e, "Lock"); lock && !lock->text.empty()) e.put("lock", box("components", box("minecraft:custom_name", str(nlohmann::json(lock->text).dump()))));
    if (const auto bees = take(e, "Bees")) e.put("bees", beesOf(*bees));
    if (NbtTag* bees = field(e, "bees"))
        for (NbtTag& b : bees->items)
            if (NbtTag* data = field(b, "entity_data")) upgradeEntity(*data, version);
    cellTo(e, "FlowerPos", "flower_pos"), cellTo(e, "ExitPortal", "exit_portal");
    for (const char* key : {"Owner", "SkullOwner"})
        if (const auto owner = take(e, key)) e.put("profile", profile(*owner));
    if (const auto name = take(e, "ExtraType"); name && !name->text.empty() && e.get("profile") == nullptr) e.put("profile", box("name", str(name->text)));
    for (const char* key : {"SkullType", "Rot"}) (void)take(e, key);
    if (e.get("SpawnData") != nullptr || e.get("EntityId") != nullptr) upgradeSpawner(e, version);
    if (e.getString("LootTable") == "minecraft:chests/village_blacksmith") e.put("LootTable", str("minecraft:chests/village/village_weaponsmith"));
    rename(e, "shards", "sherds");
    if (const NbtTag* parts = e.get("sherds"); parts != nullptr && parts->type == Type::List) e.put("sherds", sherds(NbtTag(*parts)));
}

void upgradeEntity(NbtTag& e, int version) {
    if (e.type != Type::Compound || version >= kCurrentDataVersion) return;
    const std::string was = plain(e.getString("id"));
    std::string id = currentEntity(was);
    // One kind that became several.
    if (was == "Minecart") {
        static constexpr const char* kCarts[7] = {"minecart", "chest_minecart", "furnace_minecart", "tnt_minecart", "spawner_minecart", "hopper_minecart", "command_block_minecart"};
        id = kCarts[std::clamp<std::int64_t>(take(e, "Type").value_or(NbtTag()).integer, 0, 6)];
    }
    if (version < 704) {  // (1.11)
        if (was == "EntityHorse") {
            static constexpr const char* kHorses[5] = {"horse", "donkey", "mule", "zombie_horse", "skeleton_horse"};
            id = kHorses[std::clamp<std::int64_t>(take(e, "Type").value_or(NbtTag()).integer, 0, 4)];
        } else if (was == "Skeleton") {
            const std::int64_t kind = take(e, "SkeletonType").value_or(NbtTag()).integer;
            id = kind == 1 ? "wither_skeleton" : kind == 2 ? "stray" : "skeleton";
        } else if (was == "Guardian" && e.getBool("Elder")) {
            id = "elder_guardian";
        } else if (was == "Zombie") {
            const std::int64_t kind = e.get("ZombieType") != nullptr ? e.getInt("ZombieType") : e.getBool("IsVillager") ? 1 + e.getInt("VillagerProfession") : 0;
            id = kind == 6 ? "husk" : kind > 0 ? "zombie_villager" : "zombie";
            if (id == "zombie_villager") e.put("Profession", i32(kind - 1));
        }
        for (const char* key : {"ZombieType", "IsVillager", "VillagerProfession", "Elder"}) (void)take(e, key);
    }
    if (id == "ocelot" && version < 1904 && e.getInt("CatType") > 0) id = "cat";
    if (version < 4300 && (id == "boat" || id == "chest_boat")) {
        std::string wood = take(e, "Type").value_or(NbtTag()).text;
        if (wood.empty()) wood = "oak";
        id = wood + (wood == "bamboo" ? (id == "boat" ? "_raft" : "_chest_raft") : "_" + id);
    }
    if (id == "splash_potion")
        if (const NbtTag* item = e.get("Item"); item != nullptr && plain(item->getString("id")) == "lingering_potion") id = "lingering_potion";
    if (!id.empty()) e.put("id", str(full(id)));

    // What every entity has.
    uuidTo(e, "UUID", "UUID"), uuidTo(e, "OwnerUUID", "Owner");
    if (version < kUuidInts && e.get("Owner") != nullptr && e.get("Owner")->type != Type::IntArray) uuidTo(e, "Owner", "Owner");
    if (version < kFlattened && e.get("CustomName") != nullptr) {
        const std::string name = e.getString("CustomName");
        (void)take(e, "CustomName");
        if (!name.empty()) e.put("CustomName", box("text", str(name)));
    }
    text(e, "CustomName", version);
    if (const auto fell = take(e, "FallDistance")) e.put("fall_distance", real(Type::Double, number(*fell)));
    if (const auto health = take(e, "HealF")) e.put("Health", *health);
    if (const NbtTag* health = e.get("Health"); health != nullptr && health->type == Type::Short && id != "item" && id != "experience_orb") e.put("Health", real(Type::Float, static_cast<double>(health->integer)));
    if (const auto fx = take(e, "ActiveEffects")) e.put("active_effects", effects(*fx));
    upgradeAttributes(e), upgradeGear(e, version);
    if (auto held = take(e, "Leash")) {
        uuidTo(*held, "UUID", "UUID"), cellTo(*held, "", "");
        if (held->get("X") != nullptr) e.put("leash", ints({held->getInt("X"), held->getInt("Y"), held->getInt("Z")}));
        else if (held->get("UUID") != nullptr) e.put("leash", std::move(*held));
    }
    if (const auto down = take(e, "Riding")) e.put("riding_old", *down);  // (before 1.9 it was the rider that held what it rode: turned round below)
    if (NbtTag* riders = field(e, "Passengers"))
        for (NbtTag& r : riders->items) upgradeEntity(r, version);
    if (NbtTag* item = field(e, "Item")) upgradeItem(*item, version);
    if (NbtTag* item = field(e, "item")) upgradeItem(*item, version);
    if (id == "donkey" || id == "mule" || id == "llama" || id == "trader_llama") {
        if (NbtTag* list = field(e, "Items"); list != nullptr && version < 3809)
            for (NbtTag& i : list->items) i.put("Slot", num(Type::Byte, i.getInt("Slot") - 2));
    }
    upgradeItems(e, "Items", version), upgradeItems(e, "Inventory", version);
    if (e.getString("LootTable") == "minecraft:chests/village_blacksmith") e.put("LootTable", str("minecraft:chests/village/village_weaponsmith"));

    // What hangs.
    if (e.get("TileX") != nullptr && (id == "painting" || id.ends_with("item_frame") || id == "leash_knot")) {
        e.put("block_pos", ints({e.getInt("TileX"), e.getInt("TileY"), e.getInt("TileZ")}));
        for (const char* key : {"TileX", "TileY", "TileZ"}) (void)take(e, key);
    }
    if (id == "painting") {
        if (const auto motive = take(e, "Motive")) {
            std::string name;
            const std::string old = plain(motive->text);
            for (const char c : old) name += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            e.put("variant", str(full(name == "skullandroses" ? "skull_and_roses" : name == "donkeykong" ? "donkey_kong" : name == "burningskull" ? "burning_skull" : name)));
        }
        if (const NbtTag* v = e.get("variant"); v != nullptr && v->type == Type::String) e.put("variant", str(full(v->text)));
        rename(e, "Facing", "facing");
    }
    if (version < 111 && (id == "painting" || id == "item_frame")) {  // (1.8 and before: Direction or Dir, and the block it hangs on)
        for (const char* key : {"Facing", "facing", "Direction", "Dir"})
            if (const auto dir = take(e, key)) {
                const std::int64_t to = dir->integer;
                const bool behind = std::string_view(key) == "Direction";  // (the block it hangs on was kept, not its own)
                if (behind && id == "item_frame" && e.get("ItemRotation") != nullptr) e.put("ItemRotation", num(Type::Byte, e.getInt("ItemRotation") * 2));
                static constexpr int kSteps[4][2] = {{0, 1}, {-1, 0}, {0, -1}, {1, 0}};
                if (NbtTag* at = field(e, "block_pos"); behind && at != nullptr && at->numbers.size() == 3) at->numbers.set(0, at->numbers[0] + kSteps[to & 3][0]), at->numbers.set(2, at->numbers[2] + kSteps[to & 3][1]);
                e.put(id == "painting" ? "facing" : "Facing", num(Type::Byte, to));
                break;
            }
    }
    if (id == "item_frame" && version < kFlattened && e.get("Facing") != nullptr && version >= 111) {  // (0 to 3 round about, now 0 to 5)
        static constexpr int kNow[4] = {3, 4, 2, 5};
        e.put("Facing", num(Type::Byte, kNow[e.getInt("Facing") & 3]));
    } else if (id == "item_frame" && version < 111 && e.get("Facing") != nullptr) {
        static constexpr int kNow[4] = {3, 4, 2, 5};
        e.put("Facing", num(Type::Byte, kNow[e.getInt("Facing") & 3]));
    }

    // Kinds.
    if (id == "villager" || id == "zombie_villager" || id == "wandering_trader") upgradeVillager(e, version);
    if (version < kFlattened && (id == "wolf" || id == "cat") && e.get("CollarColor") != nullptr) e.put("CollarColor", num(Type::Byte, 15 - e.getInt("CollarColor")));
    if (id == "wolf" && version < 3808) {
        if (NbtTag* list = field(e, "attributes"))
            for (NbtTag& a : list->items)
                if (a.getString("id") == "minecraft:max_health" && a.getDouble("base") == 20.0) {
                    a.put("base", real(Type::Double, 40.0));
                    e.put("Health", real(Type::Float, e.getDouble("Health", 20) * 2.0));
                }
    }
    if (id == "cat" && version < 3085)
        if (const auto kind = take(e, "CatType")) {
            static constexpr const char* kCats[11] = {"tabby", "black", "red", "siamese", "british_shorthair", "calico", "persian", "ragdoll", "white", "jellie", "all_black"};
            e.put("variant", str(full(kCats[std::clamp<std::int64_t>(kind->integer, 0, 10)])));
        }
    if (id == "frog" || id == "cat")
        if (const NbtTag* v = e.get("Variant"); v != nullptr && v->type == Type::String) rename(e, "Variant", "variant");
    if (id == "shulker" && version < kFlattened && e.getInt("Color") == 10) e.put("Color", num(Type::Byte, 16));
    if (id == "enderman" && version < kFlattened)
        if (const auto held = take(e, "carried")) {
            std::string block = held->type == Type::String ? held->text : flatBlock(static_cast<int>(held->integer), static_cast<int>(e.getInt("carriedData")));
            if (block != "air" && !block.empty()) e.put("carriedBlockState", box("id", str(full(block.substr(0, block.find('['))))));
        }
    if (version < kFlattened && (id == "minecart" || id.ends_with("_minecart")))
        if (const auto shown = take(e, "DisplayTile"); shown && e.getBool("CustomDisplayTile", true)) {
            int data = static_cast<int>(e.getInt("DisplayData"));
            e.put("DisplayState", box("id", str(full(flatItem(shown->isInteger() ? std::to_string(shown->integer) : shown->text, data)))));
        }
    if (id == "falling_block" && version < kFlattened)
        if (const auto held = take(e, "Block")) {
            int data = static_cast<int>(e.getInt("Data"));
            e.put("BlockState", box("id", str(full(flatItem(held->text, data)))));
        }
    for (const char* key : {"carriedBlockState", "BlockState", "DisplayState", "inBlockState"})
        if (NbtTag* state = field(e, key)) {
            rename(*state, "Name", "id"), rename(*state, "Properties", "properties");
            if (NbtTag* name = field(*state, "id")) name->text = full(currentBlockText(plain(name->text)));
        }
    cellTo(e, "HivePos", "hive_pos"), cellTo(e, "FlowerPos", "flower_pos"), cellTo(e, "BeamTarget", "beam_target"), cellTo(e, "PatrolTarget", "patrol_target"), cellTo(e, "WanderTarget", "wander_target");
    if (id == "turtle") {
        if (e.get("HomePosX") != nullptr) e.put("home_pos", ints({e.getInt("HomePosX"), e.getInt("HomePosY"), e.getInt("HomePosZ")}));
        for (const char* key : {"HomePosX", "HomePosY", "HomePosZ", "TravelPosX", "TravelPosY", "TravelPosZ"}) (void)take(e, key);
        rename(e, "HasEgg", "has_egg");
    }
    if (id == "fox") {
        if (const auto friends = take(e, "TrustedUUIDs"); friends && e.get("Trusted") == nullptr) {
            std::vector<NbtTag> all;
            for (NbtTag f : friends->items) {
                uuidTo(f, "UUID", "UUID");
                if (f.type == Type::IntArray) all.push_back(f);
                else if (f.get("UUID") != nullptr) all.push_back(*f.get("UUID"));
            }
            e.put("Trusted", NbtTag::ofList(std::move(all)));
        }
    }
    if (id == "spawner_minecart") upgradeSpawner(e, version);
    if (id == "slime" || id == "magma_cube") return;

    if (auto below = take(e, "riding_old"); below && below->type == Type::Compound) {
        upgradeEntity(*below, version);
        NbtTag rider = std::move(e);
        // (the lowest one is the entity; the rest ride on it in turn)
        NbtTag* top = &*below;
        while (NbtTag* list = field(*top, "Passengers")) {
            if (list->items.empty()) break;
            top = &list->items.front();
        }
        top->put("Passengers", NbtTag::ofList({std::move(rider)}));
        e = std::move(*below);
    }
}

void upgradePlayer(NbtTag& p, int version) {
    if (p.type != Type::Compound || version >= kCurrentDataVersion) return;
    uuidTo(p, "UUID", "UUID");
    static constexpr const char* kSlots[4] = {"feet", "legs", "chest", "head"};
    NbtTag worn = p.get("equipment") != nullptr ? *p.get("equipment") : NbtTag::compound();
    if (auto list = take(p, "Inventory")) {
        std::vector<NbtTag> rest;
        for (NbtTag& i : list->items) {
            upgradeItem(i, version);
            const std::int64_t slot = i.getInt("Slot");
            const char* where = slot >= 100 && slot < 104 ? kSlots[slot - 100] : slot == -106 ? "offhand" : nullptr;
            if (where == nullptr) rest.push_back(std::move(i));
            else (void)take(i, "Slot"), worn.put(where, std::move(i));
        }
        p.put("Inventory", NbtTag::ofList(std::move(rest)));
    }
    if (!worn.fields.empty()) p.put("equipment", std::move(worn));
    upgradeItems(p, "EnderItems", version);
    (void)take(p, "SelectedItem");
    if (const NbtTag* in = p.get("Dimension"); in == nullptr || in->isInteger()) {
        const std::int64_t n = in != nullptr ? in->integer : 0;
        p.put("Dimension", str(n == -1 ? "minecraft:the_nether" : n == 1 ? "minecraft:the_end" : "minecraft:overworld"));
    }
    if (p.get("SpawnX") != nullptr && p.get("respawn") == nullptr) {
        NbtTag at = box("pos", ints({p.getInt("SpawnX"), p.getInt("SpawnY"), p.getInt("SpawnZ")}));
        at.put("dimension", str(p.getString("SpawnDimension", "minecraft:overworld"))).put("yaw", real(Type::Float, p.getDouble("SpawnAngle"))).put("pitch", real(Type::Float, 0)).put("forced", flag(p.getBool("SpawnForced")));
        p.put("respawn", std::move(at));
    }
    for (const char* key : {"SpawnX", "SpawnY", "SpawnZ", "SpawnDimension", "SpawnAngle", "SpawnForced", "Spawns"}) (void)take(p, key);
    if (const auto fx = take(p, "ActiveEffects")) p.put("active_effects", effects(*fx));
    if (const auto health = take(p, "HealF")) p.put("Health", *health);
    if (const NbtTag* health = p.get("Health"); health != nullptr && health->isInteger()) p.put("Health", real(Type::Float, static_cast<double>(health->integer)));
    if (const auto fell = take(p, "FallDistance")) p.put("fall_distance", real(Type::Double, number(*fell)));
    upgradeAttributes(p);
    if (const auto at = take(p, "enteredNetherPosition")) p.put("entered_nether_pos", NbtTag::ofList({real(Type::Double, at->getDouble("x")), real(Type::Double, at->getDouble("y")), real(Type::Double, at->getDouble("z"))}));
    for (const char* key : {"ShoulderEntityLeft", "ShoulderEntityRight"})
        if (NbtTag* e = field(p, key); e != nullptr && !e->fields.empty()) upgradeEntity(*e, version);
    if (NbtTag* ridden = field(p, "RootVehicle"))
        if (NbtTag* e = field(*ridden, "Entity")) upgradeEntity(*e, version);
    if (version < kFlattened) (void)take(p, "recipeBook");  // (recipes went by other names)
    p.put("DataVersion", i32(kCurrentDataVersion));
}

void upgradeEntityChunk(NbtTag& root) {
    const int version = static_cast<int>(root.getInt("DataVersion"));
    if (version >= kCurrentDataVersion) return;
    if (NbtTag* list = field(root, "Entities"))
        for (NbtTag& e : list->items) upgradeEntity(e, version);
    root.put("DataVersion", i32(kCurrentDataVersion));
}

void upgradeMap(NbtTag& m) {
    if (const NbtTag* in = m.get("dimension"); in != nullptr && in->isInteger()) m.put("dimension", str(in->integer == -1 ? "minecraft:the_nether" : in->integer == 1 ? "minecraft:the_end" : "minecraft:overworld"));
    if (NbtTag* list = field(m, "banners"))
        for (NbtTag& b : list->items) {
            cellTo(b, "Pos", "pos"), rename(b, "Color", "color");
            if (const auto name = take(b, "Name"); name && !name->text.empty()) b.put("name", textFromJson(name->text));
        }
    if (NbtTag* list = field(m, "frames"))
        for (NbtTag& f : list->items) cellTo(f, "Pos", "pos"), rename(f, "Rotation", "rotation"), rename(f, "EntityId", "entity_id");
}

// ---------------------------------------------------------------------------------------------------------------
// The folder

bool canUpgrade(int version) { return version < kCurrentDataVersion; }  // ponytail: a snapshot of an April's first or of a version in the making is taken for what it says

namespace {
std::optional<NbtTag> readFile(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return std::nullopt;
    const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return parseNbt(bytes);
}
void writeFile(const fs::path& file, const NbtTag& root) {
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const fs::path fresh = fs::path(file) += "_new";
    {
        std::ofstream out(fresh, std::ios::binary | std::ios::trunc);
        writeNbtGzip(out, root);
        out.close();
        if (!out) throw std::runtime_error("could not write " + utf8FromPath(file.filename()) + " (is the card full?)");
    }
    fs::remove(file, ec);
    fs::rename(fresh, file, ec);
    if (ec) throw std::runtime_error("could not write " + utf8FromPath(file.filename()));
}
// Files and folders from an old place to the new one; what is there already (of a run that was cut off) stays, and the rest goes beside it.
void move(const fs::path& from, const fs::path& to) {
    std::error_code ec;
    if (!fs::exists(from, ec)) return;
    if (!fs::exists(to, ec)) {
        fs::create_directories(to.parent_path(), ec);
        fs::rename(from, to, ec);
        if (!ec) return;
        throw std::runtime_error("could not move " + utf8FromPath(from.filename()));
    }
    if (!fs::is_directory(from, ec)) return;
    std::vector<fs::path> all;
    for (fs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec)) all.push_back(it->path());
    for (const fs::path& p : all) move(p, to / p.filename());
    fs::remove(from, ec);  // (only when it is empty)
}

NbtTag wrapped(NbtTag data) { return std::move(box("data", std::move(data)).put("DataVersion", i32(kCurrentDataVersion))); }

std::string snake(const std::string& camel) {
    std::string out;
    for (const char c : camel) {
        if (std::isupper(static_cast<unsigned char>(c)) != 0) out += '_';
        out += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}
// "doDaylightCycle" "true" -> advance_time
NbtTag gameRules(const NbtTag& old) {
    static constexpr std::pair<const char*, const char*> kRules[] = {
        {"announceAdvancements", "show_advancement_messages"}, {"commandModificationBlockLimit", "max_block_modifications"}, {"doDaylightCycle", "advance_time"}, {"doEntityDrops", "entity_drops"},
        {"doImmediateRespawn", "immediate_respawn"}, {"doInsomnia", "spawn_phantoms"}, {"doLimitedCrafting", "limited_crafting"}, {"doMobLoot", "mob_drops"}, {"doMobSpawning", "spawn_mobs"},
        {"doPatrolSpawning", "spawn_patrols"}, {"doTileDrops", "block_drops"}, {"doTraderSpawning", "spawn_wandering_traders"}, {"doVinesSpread", "spread_vines"}, {"doWardenSpawning", "spawn_wardens"},
        {"doWeatherCycle", "advance_weather"}, {"maxCommandChainLength", "max_command_sequence_length"}, {"maxCommandForkCount", "max_command_forks"}, {"minecartMaxSpeed", "max_minecart_speed"},
        {"naturalRegeneration", "natural_health_regeneration"}, {"snowAccumulationHeight", "max_snow_accumulation_height"}, {"spawnRadius", "respawn_radius"}, {"commandBlocksEnabled", "command_blocks_work"},
        {"spawnerBlocksEnabled", "spawner_blocks_work"}, {"showDeathMessages", "show_death_messages"}, {"enableCommandBlocks", "command_blocks_work"}};
    static constexpr std::pair<const char*, const char*> kAgainst[] = {{"disableElytraMovementCheck", "elytra_movement_check"}, {"disablePlayerMovementCheck", "player_movement_check"}, {"disableRaids", "raids"}};
    NbtTag out = NbtTag::compound();
    // (those this version always writes, so that Firecrest's changes to them have a place to go)
    static constexpr const char* kOn[] = {"advance_time", "advance_weather", "allow_entering_nether_using_portals", "block_drops", "block_explosion_drop_decay", "command_block_output", "command_blocks_work", "drowning_damage",
                                          "elytra_movement_check", "ender_pearls_vanish_on_death", "entity_drops", "fall_damage", "fire_damage", "forgive_dead_players", "freeze_damage", "global_sound_events", "locator_bar",
                                          "log_admin_commands", "mob_drops", "mob_explosion_drop_decay", "mob_griefing", "natural_health_regeneration", "player_movement_check", "projectiles_can_break_blocks", "pvp", "raids",
                                          "send_command_feedback", "show_advancement_messages", "show_death_messages", "spawn_mobs", "spawn_monsters", "spawn_patrols", "spawn_phantoms", "spawn_wandering_traders",
                                          "spawn_wardens", "spawner_blocks_work", "spectators_generate_chunks", "spread_vines", "tnt_explodes", "water_source_conversion"};
    static constexpr const char* kOff[] = {"immediate_respawn", "keep_inventory", "lava_source_conversion", "limited_crafting", "reduced_debug_info", "tnt_explosion_drop_decay", "universal_anger"};
    static constexpr std::pair<const char*, int> kNumbers[] = {{"fire_spread_radius_around_player", 128}, {"max_block_modifications", 32768}, {"max_command_forks", 65536}, {"max_command_sequence_length", 65536},
                                                               {"max_entity_cramming", 24}, {"max_snow_accumulation_height", 1}, {"players_nether_portal_creative_delay", 0}, {"players_nether_portal_default_delay", 80},
                                                               {"players_sleeping_percentage", 100}, {"random_tick_speed", 3}, {"respawn_radius", 10}};
    for (const char* rule : kOn) out.put(full(rule), flag(true));
    for (const char* rule : kOff) out.put(full(rule), flag(false));
    for (const auto& [rule, n] : kNumbers) out.put(full(rule), i32(n));
    const auto truth = [](const NbtTag& v) { return v.type == Type::String ? v.text == "true" : v.integer != 0; };
    for (const auto& [rule, v] : old.fields) {
        if (rule.find(':') != std::string::npos) {
            out.put(rule, v);
            continue;
        }
        if (rule == "doFireTick" || rule == "allowFireTicksAwayFromPlayer") {
            if (rule == "doFireTick" && !truth(v)) out.put("minecraft:fire_spread_radius_around_player", i32(0));
            if (rule != "doFireTick" && truth(v) && out.getInt("minecraft:fire_spread_radius_around_player") != 0) out.put("minecraft:fire_spread_radius_around_player", i32(-1));
            continue;
        }
        std::string name = snake(rule);
        bool against = false;
        for (const auto& [from, to] : kRules)
            if (rule == from) name = to;
        for (const auto& [from, to] : kAgainst)
            if (rule == from) name = to, against = true;
        const NbtTag* usual = out.get(full(name));
        if (usual == nullptr) continue;  // (a mod's)
        const bool on = truth(v);
        out.put(full(name), usual->type == Type::Byte ? flag(on != against) : i32(v.type == Type::String ? std::atoll(v.text.c_str()) : v.integer));
    }
    return out;
}

// The land: WorldGenSettings, or before 1.16 a name and options.
NbtTag generation(const NbtTag& d, int version) {
    NbtTag out = NbtTag::compound(), dimensions = NbtTag::compound();
    const auto noise = [](const char* settings, NbtTag source) { return std::move(box("type", str("minecraft:noise")).put("settings", str(settings)).put("biome_source", std::move(source))); };
    const auto preset = [](const char* name) { return std::move(box("type", str("minecraft:multi_noise")).put("preset", str(name))); };
    const auto flat = [&](const NbtTag* old, const std::string& written) {
        std::vector<NbtTag> layers;
        std::string biome = "minecraft:plains";
        const auto layer = [&](std::string block, std::int64_t height) { layers.push_back(std::move(box("block", str(full(block))).put("height", i32(height)))); };
        if (version < kDeepWorld) layer("air", 64);  // (it began at 0)
        if (old != nullptr && old->get("layers") != nullptr) {
            for (const NbtTag& l : old->get("layers")->items) layer(currentBlockText(plain(l.getString("block", "minecraft:air"))), l.getInt("height", 1));
            biome = currentBiome(old->getString("biome", biome));
        } else {  // "3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;1;village"; before 1.8 "2;7,2x3,2;1;"
            std::vector<std::string> parts{""};
            for (const char c : written.empty() ? std::string("3;minecraft:bedrock,2*minecraft:dirt,minecraft:grass;1") : written) {
                if (c == ';') parts.emplace_back();
                else parts.back() += c;
            }
            const std::size_t from = parts[0].find_first_not_of("0123456789") == std::string::npos ? 1 : 0;  // (its version comes first)
            std::string one;
            for (const char c : (from < parts.size() ? parts[from] : std::string()) + ",") {
                if (c != ',') {
                    one += c;
                    continue;
                }
                std::size_t cut = one.find('*');
                if (cut == std::string::npos && from == 1 && parts[0] != "3") cut = one.find('x');
                const int height = cut != std::string::npos ? std::atoi(one.c_str()) : 1;
                std::string block = cut != std::string::npos ? one.substr(cut + 1) : one;
                int data = 0;
                if (const std::size_t colon = block.rfind(':'); colon != std::string::npos && colon + 1 < block.size() && block.find_first_not_of("0123456789", colon + 1) == std::string::npos)
                    data = std::atoi(block.c_str() + colon + 1), block.resize(colon);
                if (!block.empty() && height > 0) layer(flatItem(block, data), height);
                one.clear();
            }
            if (from + 1 < parts.size() && !parts[from + 1].empty()) {
                const std::string& b = parts[from + 1];
                biome = b.find_first_not_of("0123456789") == std::string::npos ? full(biomeByNumber(std::atoi(b.c_str()))) : currentBiome(full(b));
            }
        }
        NbtTag settings = box("biome", str(biome));
        settings.put("layers", NbtTag::ofList(std::move(layers))).put("features", flag(old != nullptr && old->getBool("features"))).put("lakes", flag(old != nullptr && old->getBool("lakes")));
        if (old != nullptr && old->get("structure_overrides") != nullptr) settings.put("structure_overrides", *old->get("structure_overrides"));
        return std::move(box("type", str("minecraft:flat")).put("settings", std::move(settings)));
    };
    NbtTag ground;
    if (const NbtTag* had = d.get("WorldGenSettings")) {
        out.put("seed", num(Type::Long, had->getInt("seed"))).put("generate_structures", flag(had->get("generate_features") != nullptr ? had->getBool("generate_features") : had->getBool("generate_structures", true)));
        out.put("bonus_chest", flag(had->getBool("bonus_chest")));
        if (const NbtTag* all = had->get("dimensions")) dimensions = *all;
        for (auto& [id, dim] : dimensions.fields) {
            NbtTag* g = field(dim, "generator");
            if (g == nullptr) continue;
            (void)take(*g, "seed");
            NbtTag* source = field(*g, "biome_source");
            if (plain(g->getString("type")) == "flat") {
                if (version < kDeepWorld || field(*g, "settings") == nullptr) *g = flat(g->get("settings"), "");
            } else if (source != nullptr) {
                const std::string type = plain(source->getString("type"));
                (void)take(*source, "seed");
                if (type == "vanilla_layered") {
                    if (source->getBool("large_biomes") && plain(g->getString("settings")) == "overworld") g->put("settings", str("minecraft:large_biomes"));
                    *source = preset("minecraft:overworld");
                } else if (type == "fixed") {
                    source->put("biome", str(currentBiome(source->getString("biome"))));
                }
            }
        }
    } else {
        const std::string kind = d.getString("generatorName", "default");
        const NbtTag* options = d.get("generatorOptions");
        const NbtTag* asTag = options != nullptr && options->type == Type::Compound ? options : nullptr;
        out.put("seed", num(Type::Long, d.getInt("RandomSeed"))).put("generate_structures", flag(d.getBool("MapFeatures", true))).put("bonus_chest", flag(false));
        std::string lower;
        for (const char c : kind) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (lower == "flat") ground = flat(asTag, options != nullptr ? options->text : std::string());
        else if (lower == "largebiomes") ground = noise("minecraft:large_biomes", preset("minecraft:overworld"));
        else if (lower == "amplified") ground = noise("minecraft:amplified", preset("minecraft:overworld"));
        else if (lower == "buffet" && asTag != nullptr) {
            std::string biome = "minecraft:ocean";
            if (const NbtTag* source = asTag->get("biome_source"))
                if (const NbtTag* o = source->get("options"))
                    if (const NbtTag* list = o->get("biomes"); list != nullptr && !list->items.empty()) biome = currentBiome(list->items[0].text);
            ground = noise("minecraft:overworld", std::move(box("type", str("minecraft:fixed")).put("biome", str(biome))));
        } else {
            ground = noise("minecraft:overworld", preset("minecraft:overworld"));  // (a customized one's own settings are gone from the game, too)
        }
        dimensions.put("minecraft:overworld", std::move(box("type", str("minecraft:overworld")).put("generator", std::move(ground))));
    }
    const auto dimension = [&](const char* id, NbtTag generator) {
        if (dimensions.get(id) == nullptr) dimensions.put(id, std::move(box("type", str(id)).put("generator", std::move(generator))));
    };
    dimension("minecraft:overworld", noise("minecraft:overworld", preset("minecraft:overworld")));
    dimension("minecraft:the_nether", noise("minecraft:nether", preset("minecraft:nether")));
    dimension("minecraft:the_end", noise("minecraft:end", box("type", str("minecraft:the_end"))));
    out.put("dimensions", std::move(dimensions));
    return out;
}

void scoreboard(NbtTag& board, int version) {
    if (NbtTag* list = field(board, "Objectives"))
        for (NbtTag& o : list->items) {
            if (version >= kFlattened) text(o, "DisplayName", version);
            const std::string what = o.getString("CriteriaName");
            if (version < kFlattened && what.rfind("stat.", 0) == 0) o.put("CriteriaName", str("dummy"));  // (the game renames them; a score that counts itself goes on by hand)
        }
    if (NbtTag* list = field(board, "Teams"))
        for (NbtTag& t : list->items) {
            rename(t, "Prefix", "MemberNamePrefix"), rename(t, "Suffix", "MemberNameSuffix");
            if (version >= kFlattened)
                for (const char* key : {"DisplayName", "MemberNamePrefix", "MemberNameSuffix"}) text(t, key, version);
        }
    if (NbtTag* slots = field(board, "DisplaySlots")) {
        static constexpr const char* kNames[3] = {"list", "sidebar", "below_name"};
        for (auto& [key, v] : slots->fields)
            if (key.rfind("slot_", 0) == 0) {
                const int n = std::atoi(key.c_str() + 5);
                if (n < 3) key = kNames[n];
                else if (n < 19) {
                    static constexpr const char* kTeams[16] = {"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray", "dark_gray", "blue", "green", "aqua", "red", "light_purple", "yellow", "white"};
                    key = std::string("sidebar.team.") + kTeams[n - 3];
                }
            }
    }
}

// {"stat.mineBlock.minecraft.stone": 5} -> {"stats": {"minecraft:mined": {"minecraft:stone": 5}}}
void statistics(const fs::path& file) {
    std::ifstream in(file, std::ios::binary);
    const auto old = nlohmann::json::parse(in, nullptr, false);
    in.close();
    if (!old.is_object() || old.contains("stats")) return;
    static constexpr std::pair<const char*, const char*> kGroups[] = {{"mineBlock", "mined"}, {"craftItem", "crafted"}, {"useItem", "used"}, {"breakItem", "broken"}, {"pickup", "picked_up"}, {"drop", "dropped"},
                                                                      {"killEntity", "killed"}, {"entityKilledBy", "killed_by"}};
    static constexpr std::pair<const char*, const char*> kNamed[] = {
        {"playOneMinute", "play_time"}, {"cakeSlicesEaten", "eat_cake_slice"}, {"cauldronFilled", "fill_cauldron"}, {"cauldronUsed", "use_cauldron"}, {"armorCleaned", "clean_armor"}, {"bannerCleaned", "clean_banner"},
        {"brewingstandInteraction", "interact_with_brewingstand"}, {"beaconInteraction", "interact_with_beacon"}, {"dropperInspected", "inspect_dropper"}, {"hopperInspected", "inspect_hopper"},
        {"dispenserInspected", "inspect_dispenser"}, {"noteblockPlayed", "play_noteblock"}, {"noteblockTuned", "tune_noteblock"}, {"flowerPotted", "pot_flower"}, {"trappedChestTriggered", "trigger_trapped_chest"},
        {"enderchestOpened", "open_enderchest"}, {"itemEnchanted", "enchant_item"}, {"recordPlayed", "play_record"}, {"furnaceInteraction", "interact_with_furnace"},
        {"craftingTableInteraction", "interact_with_crafting_table"}, {"chestOpened", "open_chest"}, {"shulkerBoxOpened", "open_shulker_box"}};
    nlohmann::json now = nlohmann::json::object();
    for (const auto& [key, v] : old.items()) {
        if (key.rfind("stat.", 0) != 0 || !v.is_number_integer()) continue;
        const std::string rest = key.substr(5), group = rest.substr(0, rest.find('.'));
        if (group == rest) {
            std::string name = snake(rest);
            for (const auto& [from, to] : kNamed)
                if (rest == from) name = to;
            now["minecraft:custom"]["minecraft:" + name] = v;
            continue;
        }
        std::string what = rest.substr(group.size() + 1);
        for (const auto& [from, to] : kGroups) {
            if (group != from) continue;
            const bool mob = group == "killEntity" || group == "entityKilledBy";
            if (what.rfind("minecraft.", 0) == 0) what = what.substr(10);
            int damage = 0;
            now[std::string("minecraft:") + to]["minecraft:" + (mob ? currentEntity(what) : flatItem(what, damage))] = v;
        }
    }
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << nlohmann::json({{"stats", now}, {"DataVersion", kCurrentDataVersion}}).dump();
}
}  // namespace

std::string upgradeGameFolder(const fs::path& world, const std::function<void(float)>& progress) try {
    const auto step = [&](float at) {
        if (progress) progress(at);
    };
    auto root = readFile(world / "level.dat");
    NbtTag* d = root ? field(*root, "Data") : nullptr;
    if (d == nullptr) return "level.dat cannot be read.";
    const int version = static_cast<int>(d->getInt("DataVersion"));
    if (version >= kCurrentDataVersion) return {};
    log::line("the game's world: upgrading %s from %d (%s) to %d\n", utf8FromPath(world.filename()).c_str(), version, d->get("Version") != nullptr ? d->get("Version")->getString("Name").c_str() : "?", kCurrentDataVersion);
    std::error_code ec;
    if (!fs::exists(world / "level.dat_before", ec)) fs::copy_file(world / "level.dat", world / "level.dat_before", ec);
    const fs::path shared = world / "data" / "minecraft", dims = world / "dimensions" / "minecraft";

    // The dimensions. (Before 1.16 a server's Nether and End may lie in <world>_nether: not looked for.)
    for (const char* kind : {"region", "entities", "poi"}) {
        move(world / kind, dims / "overworld" / kind);
        move(world / "DIM-1" / kind, dims / "the_nether" / kind);
        move(world / "DIM1" / kind, dims / "the_end" / kind);
    }
    step(0.4f);
    for (const auto& [from, to] : {std::pair{"DIM-1", "the_nether"}, {"DIM1", "the_end"}}) {
        for (const char* file : {"raids", "raids_end", "chunks", "random_sequences"}) move(world / from / "data" / (std::string(file) + ".dat"), dims / to / "data" / "minecraft" / (std::string(file == std::string_view("raids_end") ? "raids" : file) + ".dat"));
        fs::remove(world / from / "data", ec), fs::remove(world / from, ec);  // (when nothing is left in them)
    }
    // The players.
    move(world / "playerdata", world / "players" / "data"), move(world / "stats", world / "players" / "stats"), move(world / "advancements", world / "players" / "advancements");
    if (version < kFlattened) {
        std::vector<fs::path> all;
        for (fs::directory_iterator it(world / "players" / "stats", ec), end; !ec && it != end; it.increment(ec)) all.push_back(it->path());
        for (const fs::path& p : all) statistics(p);
    }
    step(0.5f);

    // data/: each file where it is now. An older version's files stay as they are inside, unless Firecrest reads them (the game upgrades its own).
    std::vector<fs::path> files;
    for (fs::directory_iterator it(world / "data", ec), end; !ec && it != end; it.increment(ec))
        if (it->path().extension() == ".dat") files.push_back(it->path());
    for (const fs::path& f : files) {
        const std::string name = utf8FromPath(f.stem());
        if (name.rfind("map_", 0) == 0) move(f, shared / "maps" / (name.substr(4) + ".dat"));
        else if (name == "idcounts") {
            auto old = readFile(f);
            const NbtTag* in = old && old->get("data") != nullptr ? old->get("data") : old ? &*old : nullptr;
            writeFile(shared / "maps" / "last_id.dat", wrapped(box("map", i32(in != nullptr ? in->getInt("map", -1) : -1))));
            fs::remove(f, ec);
        } else if (name.rfind("command_storage_", 0) == 0) move(f, world / "data" / name.substr(16) / "command_storage.dat");
        else if (name == "raids" || name == "chunks") move(f, dims / "overworld" / "data" / "minecraft" / (name == "chunks" ? "chunk_tickets.dat" : "raids.dat"));
        else if (name == "scoreboard") {
            if (auto board = readFile(f)) {
                if (NbtTag* in = field(*board, "data")) scoreboard(*in, version);
                writeFile(shared / "scoreboard.dat", board->put("DataVersion", i32(kCurrentDataVersion)));
            }
            fs::remove(f, ec);
        } else if (name == "random_sequences" || name == "stopwatches") move(f, shared / (name + ".dat"));
        // (villages, Mineshaft.dat, Temple.dat and the like: the game has no use for them any more)
    }
    step(0.7f);

    // level.dat's parts in files of their own, for a world of before 26.1 (a newer one has them).
    if (d->get("WorldGenSettings") != nullptr || !fs::exists(shared / "world_gen_settings.dat", ec)) {
        writeFile(shared / "world_gen_settings.dat", wrapped(generation(*d, version)));
        writeFile(shared / "game_rules.dat", wrapped(gameRules(d->get("GameRules") != nullptr ? *d->get("GameRules") : d->get("game_rules") != nullptr ? *d->get("game_rules") : NbtTag::compound())));
        writeFile(shared / "weather.dat", wrapped(std::move(box("clear_weather_time", i32(d->getInt("clearWeatherTime"))).put("rain_time", i32(d->getInt("rainTime"))).put("thunder_time", i32(d->getInt("thunderTime"))).put("raining", flag(d->getBool("raining"))).put("thundering", flag(d->getBool("thundering"))))));
        writeFile(shared / "world_clocks.dat", wrapped(box("minecraft:overworld", box("total_ticks", num(Type::Long, d->getInt("DayTime", d->getInt("Time")))))));
        writeFile(shared / "wandering_trader.dat", wrapped(std::move(box("spawn_delay", i32(d->getInt("WanderingTraderSpawnDelay", 24000))).put("spawn_chance", i32(d->getInt("WanderingTraderSpawnChance", 25))))));
        if (d->get("BorderSize") != nullptr) {
            NbtTag b = NbtTag::compound();
            for (const auto& [from, to] : {std::pair{"BorderCenterX", "center_x"}, {"BorderCenterZ", "center_z"}, {"BorderSize", "size"}, {"BorderSizeLerpTarget", "lerp_target"}, {"BorderDamagePerBlock", "damage_per_block"}, {"BorderSafeZone", "safe_zone"}})
                b.put(to, real(Type::Double, d->getDouble(from, std::string_view(to) == "damage_per_block" ? 0.2 : 0.0)));
            b.put("lerp_time", num(Type::Long, d->getInt("BorderSizeLerpTime"))).put("warning_blocks", i32(static_cast<std::int64_t>(d->getDouble("BorderWarningBlocks", 5)))).put("warning_time", i32(static_cast<std::int64_t>(d->getDouble("BorderWarningTime", 15))));
            writeFile(dims / "overworld" / "data" / "minecraft" / "world_border.dat", wrapped(std::move(b)));
        }
        const NbtTag* fight = d->get("DragonFight");
        if (fight == nullptr && d->get("DimensionData") != nullptr && d->get("DimensionData")->get("1") != nullptr) fight = d->get("DimensionData")->get("1")->get("DragonFight");
        if (fight != nullptr && !fight->fields.empty()) {
            NbtTag f = box("dragon_killed", flag(fight->getBool("DragonKilled")));
            f.put("previously_killed", flag(fight->getBool("PreviouslyKilled"))).put("needs_state_scanning", flag(true));
            NbtTag left = ints({});
            if (const NbtTag* g = fight->get("Gateways")) {
                left.numbers = g->numbers;
                for (const NbtTag& one : g->items) left.numbers.push_back(one.integer);
            }
            f.put("gateways", std::move(left));
            if (const NbtTag* at = fight->get("ExitPortalLocation")) f.put("exit_portal_location", at->type == Type::IntArray ? *at : ints({at->getInt("X"), at->getInt("Y"), at->getInt("Z")}));
            writeFile(dims / "the_end" / "data" / "minecraft" / "ender_dragon_fight.dat", wrapped(std::move(f)));
        }
        if (NbtTag* bars = field(*d, "CustomBossEvents"); bars != nullptr && !bars->fields.empty()) {
            for (auto& [id, bar] : bars->fields) {
                text(bar, "Name", version);
                if (NbtTag* players = field(bar, "Players"))
                    for (NbtTag& p : players->items)
                        if (p.type == Type::Compound) p = uuidOf(p.getInt("M"), p.getInt("L"));
            }
            writeFile(shared / "custom_boss_events.dat", wrapped(*bars));
        }
    }
    step(0.85f);

    // The player of a singleplayer world was in level.dat until 26.1.
    if (NbtTag* p = field(*d, "Player"); p != nullptr && !p->fields.empty()) {
        upgradePlayer(*p, p->get("DataVersion") != nullptr ? static_cast<int>(p->getInt("DataVersion")) : version);
        const NbtTag* id = p->get("UUID");
        const std::vector<std::int64_t> n = id != nullptr && id->numbers.size() == 4 ? id->numbers.list() : std::vector<std::int64_t>{0, 0, 0, 1};
        if (id == nullptr) p->put("UUID", ints(n));
        char name[40];
        const auto u = [&](std::size_t i) { return static_cast<unsigned>(n[i] & 0xFFFFFFFF); };
        std::snprintf(name, sizeof name, "%08x-%04x-%04x-%04x-%04x%08x", u(0), u(1) >> 16, u(1) & 0xFFFF, u(2) >> 16, u(2) & 0xFFFF, u(3));
        writeFile(world / "players" / "data" / (std::string(name) + ".dat"), *p);
        d->put("singleplayer_uuid", ints(n));
    }

    // Last, level.dat itself.
    if (d->get("difficulty_settings") == nullptr) {
        static constexpr const char* kLevels[4] = {"peaceful", "easy", "normal", "hard"};
        d->put("difficulty_settings", std::move(box("difficulty", str(kLevels[d->getInt("Difficulty", 2) & 3])).put("hardcore", flag(d->getBool("hardcore"))).put("locked", flag(d->getBool("DifficultyLocked")))));
    }
    if (d->get("spawn") == nullptr)
        d->put("spawn", std::move(box("dimension", str("minecraft:overworld")).put("pos", ints({d->getInt("SpawnX"), d->getInt("SpawnY", 64), d->getInt("SpawnZ")})).put("yaw", real(Type::Float, d->getDouble("SpawnAngle"))).put("pitch", real(Type::Float, 0))));
    if (NbtTag* packs = field(*d, "DataPacks"); packs == nullptr) d->put("DataPacks", std::move(box("Enabled", NbtTag::ofList({str("vanilla")})).put("Disabled", NbtTag::ofList({}))));
    std::erase_if(d->fields, [](const auto& f) {
        static constexpr std::string_view kGone[] = {"Player", "WorldGenSettings", "RandomSeed", "generatorName", "generatorVersion", "generatorOptions", "legacy_custom_options", "MapFeatures", "SizeOnDisk", "GameRules", "game_rules",
                                                     "Difficulty", "DifficultyLocked", "hardcore", "SpawnX", "SpawnY", "SpawnZ", "SpawnAngle", "raining", "rainTime", "thundering", "thunderTime", "clearWeatherTime", "DayTime",
                                                     "DimensionData", "DragonFight", "CustomBossEvents", "ScheduledEvents", "WanderingTraderSpawnDelay", "WanderingTraderSpawnChance", "WanderingTraderId", "BorderCenterX",
                                                     "BorderCenterZ", "BorderSize", "BorderSafeZone", "BorderWarningBlocks", "BorderWarningTime", "BorderSizeLerpTime", "BorderSizeLerpTarget", "BorderDamagePerBlock"};
        return std::find(std::begin(kGone), std::end(kGone), f.first) != std::end(kGone);
    });
    if (d->get("initialized") == nullptr) d->put("initialized", flag(true));
    d->put("version", i32(19133)).put("DataVersion", i32(kCurrentDataVersion));
    d->put("Version", std::move(box("Id", i32(kCurrentDataVersion)).put("Name", str(kCurrentVersionName)).put("Series", str("main")).put("Snapshot", flag(false))));
    ExchangeNote note;
    note.there = true, note.time = d->getInt("Time"), note.lastPlayed = d->getInt("LastPlayed"), note.from = version;
    if (!writeExchangeNote(world, note)) return "Its folder cannot be written to.";
    writeFile(world / "level.dat", *root);
    step(1.0f);
    return {};
} catch (const std::exception& e) {
    log::line("the game's world: the upgrade stopped: %s\n", e.what());
    return std::string("The upgrade stopped: ") + e.what() + ". It goes on when the world is opened again.";
}

}  // namespace falcon
