// Enchantments: the stack's component, the game's definitions, the enchanting table's picks (docs/horizon-parity-gaps.md, Stage 6).
#include "falcon/assets/data_packs.hpp"
#include "falcon/assets/file_bundle.hpp"
#include "falcon/world/enchantments.hpp"

#include "falcon/world/brewing.hpp"
#include "falcon/world/effects.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/recipes.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <set>

namespace falcon {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string stripNs(std::string s) {
    if (s.rfind("minecraft:", 0) == 0) s.erase(0, 10);
    return s;
}

// {"minecraft:sharpness":5,...} (or {sharpness:5}, or the older {levels:{...}}): the pairs, from `text` at `pos` (its '{').
void parseLevels(const std::string& text, std::size_t& pos, std::vector<std::pair<std::string, int>>& out) {
    if (pos >= text.size() || text[pos] != '{') return;
    ++pos;
    while (pos < text.size()) {
        while (pos < text.size() && (text[pos] == ' ' || text[pos] == ',')) ++pos;
        if (pos >= text.size() || text[pos] == '}') {
            ++pos;
            return;
        }
        std::string key;
        if (text[pos] == '"') {
            const std::size_t end = text.find('"', pos + 1);
            if (end == std::string::npos) return;
            key = text.substr(pos + 1, end - pos - 1);
            pos = end + 1;
        } else {
            const std::size_t end = text.find_first_of(":=", pos);
            if (end == std::string::npos) return;
            key = text.substr(pos, end - pos);
            pos = end;
        }
        while (pos < text.size() && text[pos] == ' ') ++pos;
        if (pos >= text.size() || (text[pos] != ':' && text[pos] != '=')) return;
        ++pos;
        while (pos < text.size() && text[pos] == ' ') ++pos;
        if (pos < text.size() && text[pos] == '{') {
            if (stripNs(key) == "levels") parseLevels(text, pos, out);
            else {  // (something else: skip it)
                int depth = 0;
                for (; pos < text.size(); ++pos) {
                    if (text[pos] == '{') ++depth;
                    else if (text[pos] == '}' && --depth == 0) {
                        ++pos;
                        break;
                    }
                }
            }
            continue;
        }
        const int level = std::atoi(text.c_str() + pos);
        while (pos < text.size() && (std::isdigit(static_cast<unsigned char>(text[pos])) || text[pos] == '-' || text[pos] == 'b' || text[pos] == 's')) ++pos;
        if (stripNs(key) != "show_in_tooltip") out.emplace_back(stripNs(key), level);
    }
}

std::optional<json> readJson(const fs::path& path) {
    std::istringstream in = datapacks::open(path);
    if (!in) return std::nullopt;
    json doc = json::parse(in, nullptr, false);
    if (doc.is_discarded()) return std::nullopt;
    return doc;
}

}  // namespace

std::vector<std::pair<std::string, int>> enchantmentList(const ItemStack& stack, bool stored) {
    std::vector<std::pair<std::string, int>> out;
    if (stack.components.empty()) return out;
    for (const auto& [name, entry] : componentEntries(stack.components)) {
        if (name != (stored ? "stored_enchantments" : "enchantments")) continue;
        std::size_t pos = entry.find('{');
        if (pos != std::string::npos) parseLevels(entry, pos, out);
    }
    return out;
}

std::string armorTrim(const ItemStack& s) {
    if (s.isEmpty() || s.components.find("trim") == std::string::npos) return {};
    for (const auto& [name, entry] : componentEntries(s.components)) {
        if (name != "trim" && name != "minecraft:trim") continue;
        const auto field = [&text = entry](const char* key) {
            std::size_t at = text.find(key);
            if (at == std::string::npos || (at = text.find_first_not_of(" :\"'", at + std::strlen(key))) == std::string::npos) return std::string();
            std::string v = text.substr(at, text.find_first_of("\"',}", at) - at);
            return v.starts_with("minecraft:") ? v.substr(10) : v;
        };
        const std::string pattern = field("pattern"), material = field("material");
        return pattern.empty() || material.empty() ? std::string() : pattern + "/" + material;
    }
    return {};
}

namespace {
std::mutex gTrimMutex;
std::map<std::string, TrimPart> gTrimMaterials, gTrimPatterns;

std::optional<TrimPart> trimPart(const std::map<std::string, TrimPart>& of, const std::string& id) {
    const std::lock_guard<std::mutex> lock(gTrimMutex);
    const auto it = of.find(id);
    return it == of.end() ? std::nullopt : std::optional<TrimPart>(it->second);
}
}  // namespace

void loadTrims(const fs::path& dir) {
    const auto load = [&](const char* folder, const char* assetKey) {
        std::map<std::string, TrimPart> out;
        const fs::path root = dir / "data" / "minecraft" / folder;
        for (const fs::path& file : datapacks::list(root)) {
            const auto doc = readJson(file);
            if (!doc || !doc->is_object()) continue;
            TrimPart p;
            p.asset = doc->value(assetKey, std::string());
            if (const auto d = doc->find("description"); d != doc->end() && d->is_object()) {
                p.translate = d->value("translate", std::string());
                const std::string c = d->value("color", std::string());  // (ponytail: #rrggbb only, a named colour stays grey)
                if (c.size() == 7 && c[0] == '#') p.color = 0xFF000000u | static_cast<std::uint32_t>(std::strtoul(c.c_str() + 1, nullptr, 16));
            }
            out.emplace(stripNs(datapacks::idOf(root, file)), std::move(p));
        }
        return out;
    };
    auto materials = load("trim_material", "palette_id"), patterns = load("trim_pattern", "asset_id");
    const std::lock_guard<std::mutex> lock(gTrimMutex);
    gTrimMaterials = std::move(materials);
    gTrimPatterns = std::move(patterns);
}

std::optional<TrimPart> trimMaterial(const std::string& id) { return trimPart(gTrimMaterials, id); }
std::optional<TrimPart> trimPattern(const std::string& id) { return trimPart(gTrimPatterns, id); }

bool hasFoil(const ItemStack& s) {
    if (s.isEmpty()) return false;
    if (s.components.find("enchantment_glint_override") != std::string::npos) {
        for (const auto& [name, entry] : componentEntries(s.components)) {
            if (name == "enchantment_glint_override") return entry.find("true") != std::string::npos || entry.ends_with("1b");
        }
    }
    if (s.type().glint || isEnchanted(s)) return true;
    // A potion with an effect shines (PotionItem.isFoil until 1.19.4, when the game took it away: Ty wants it, 2026-12-24).
    const std::string& name = s.type().name;
    return (name == "potion" || name == "splash_potion" || name == "lingering_potion") &&
           (!potionEffects(potionNameOf(s)).empty() || s.components.find("custom_effects") != std::string::npos);
}

std::array<float, 2> glintUv(float u, float v, float scale, double millis, float speed) {
    const auto ticks = static_cast<std::int64_t>(millis * static_cast<double>(speed) * 8.0);
    const float o0 = static_cast<float>(ticks % 110000) / 110000.0f;
    const float o1 = static_cast<float>(ticks % 30000) / 30000.0f;
    const float c = std::cos(3.14159265f / 18.0f) * scale, s = std::sin(3.14159265f / 18.0f) * scale;  // (translate(-o0, o1) * rotateZ(10 degrees) * scale)
    return {u * c - v * s - o0, u * s + v * c + o1};
}

double soulSpeedEfficiency(int level) { return std::min(1.0, 0.35 * level); }

double sneakingSpeedFor(int level) { return 0.3 + 0.15 * level; }

std::vector<std::array<int, 2>> frostWalkerCells(double x, double z, int level) {
    const int radius = 2 + level;
    const int cx = static_cast<int>(std::floor(x)), cz = static_cast<int>(std::floor(z));
    std::vector<std::array<int, 2>> out;
    for (int dz = -radius; dz <= radius; ++dz) {
        for (int dx = -radius; dx <= radius; ++dx) {
            const double ex = cx + dx + 0.5 - x, ez = cz + dz + 0.5 - z;
            if (ex * ex + ez * ez < radius * radius) out.push_back({cx + dx, cz + dz});
        }
    }
    return out;
}

int enchantmentLevel(const ItemStack& stack, std::string_view id, bool stored) {
    if (stack.components.find("enchantments") == std::string::npos) return 0;
    for (const auto& [name, level] : enchantmentList(stack, stored)) {
        if (name == id) return level;
    }
    return 0;
}

void setEnchantments(ItemStack& stack, const std::vector<std::pair<std::string, int>>& list, bool stored) {
    const char* key = stored ? "stored_enchantments" : "enchantments";
    if (list.empty()) {
        stack.components = editComponents(stack.components, {key});
        return;
    }
    std::string value = "{";
    for (std::size_t i = 0; i < list.size(); ++i) value += (i ? "," : "") + std::string("\"minecraft:") + list[i].first + "\":" + std::to_string(list[i].second);
    value += "}";
    stack.components = editComponents(stack.components, {}, key, value);
}

bool EnchantmentDef::supports(Item item) const { return std::binary_search(supported.begin(), supported.end(), itemId(item)); }

bool EnchantmentDef::isPrimary(Item item) const {
    const auto& list = primary.empty() ? supported : primary;
    return std::binary_search(list.begin(), list.end(), itemId(item));
}

std::shared_ptr<const Enchantments> Enchantments::load(const fs::path& dir, std::string& error) {
    const fs::path root = dir / "data" / "minecraft" / "enchantment";
    if (!bundle::isFolder(root)) {
        error = "no enchantments in " + root.string();
        return nullptr;
    }
    std::string tagError;
    const ItemTags items = ItemTags::load(dir, itemRegistry(), tagError);
    // The enchantment tags, flattened in their order.
    const fs::path tagRoot = dir / "data" / "minecraft" / "tags" / "enchantment";
    std::map<std::string, std::vector<std::string>> resolved;
    std::set<std::string> busy;
    const std::function<const std::vector<std::string>&(const std::string&)> tag = [&](const std::string& name) -> const std::vector<std::string>& {
        static const std::vector<std::string> kNone;
        if (const auto it = resolved.find(name); it != resolved.end()) return it->second;
        if (!busy.insert(name).second) return kNone;
        std::vector<std::string> out;
        if (const auto doc = readJson(datapacks::in(tagRoot, name)); doc && doc->contains("values")) {
            for (const json& v : (*doc)["values"]) {
                const std::string s = v.is_string() ? v.get<std::string>() : v.is_object() ? v.value("id", std::string()) : std::string();
                if (s.empty()) continue;
                if (s[0] == '#') {
                    for (const std::string& e : tag(stripNs(s.substr(1)))) out.push_back(e);
                } else {
                    out.push_back(stripNs(s));
                }
            }
        }
        return resolved[name] = std::move(out);
    };
    const auto itemsOf = [&](const json& j) {
        std::vector<std::uint16_t> out;
        const auto add = [&](const std::string& s) {
            if (s.empty()) return;
            if (s[0] == '#') {
                const auto& ids = items.items(stripNs(s.substr(1)));
                out.insert(out.end(), ids.begin(), ids.end());
            } else if (const auto item = itemRegistry().find(s)) {
                out.push_back(itemId(*item));
            }
        };
        if (j.is_string()) add(j.get<std::string>());
        else if (j.is_array())
            for (const json& e : j)
                if (e.is_string()) add(e.get<std::string>());
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return out;
    };
    std::vector<EnchantmentDef> defs;
    for (const fs::path& file : datapacks::list(root)) {
        const auto doc = readJson(file);
        if (!doc || !doc->is_object()) continue;
        EnchantmentDef d;
        d.id = stripNs(datapacks::idOf(root, file));
        d.weight = doc->value("weight", 1);
        d.maxLevel = doc->value("max_level", 1);
        d.anvilCost = doc->value("anvil_cost", 1);
        if (const auto c = doc->find("min_cost"); c != doc->end() && c->is_object()) d.minBase = c->value("base", 1), d.minPer = c->value("per_level_above_first", 0);
        if (const auto c = doc->find("max_cost"); c != doc->end() && c->is_object()) d.maxBase = c->value("base", 1), d.maxPer = c->value("per_level_above_first", 0);
        if (doc->contains("supported_items")) d.supported = itemsOf((*doc)["supported_items"]);
        if (doc->contains("primary_items")) d.primary = itemsOf((*doc)["primary_items"]);
        if (const auto x = doc->find("exclusive_set"); x != doc->end()) {
            if (x->is_string()) {
                const std::string s = x->get<std::string>();
                if (!s.empty() && s[0] == '#') d.exclusive = tag(stripNs(s.substr(1)));
                else d.exclusive.push_back(stripNs(s));
            } else if (x->is_array()) {
                for (const json& e : *x)
                    if (e.is_string()) d.exclusive.push_back(stripNs(e.get<std::string>()));
            }
        }
        defs.push_back(std::move(d));
    }
    if (defs.empty()) {
        error = "no enchantment could be read from " + root.string();
        return nullptr;
    }
    auto made = make(std::move(defs), tag("in_enchanting_table"));
    const fs::path provider = dir / "data" / "minecraft" / "enchantment_provider" / "mob_spawn_equipment.json";
    if (!datapacks::provided(provider)) return made;
    const auto doc = readJson(provider);
    if (!doc || !doc->is_object()) return made;
    Provider p;
    p.type = stripNs(doc->value("type", std::string()));
    const auto names = [&](const json& j) {
        const auto add = [&](const std::string& s) {
            if (s.empty()) return;
            if (s[0] != '#') return p.pool.push_back(stripNs(s));
            for (const std::string& e : tag(stripNs(s.substr(1)))) p.pool.push_back(e);
        };
        if (j.is_string()) add(j.get<std::string>());
        for (const json& e : j.is_array() ? j : json::array())
            if (e.is_string()) add(e.get<std::string>());
    };
    if (p.type == "single") {
        names(doc->value("enchantment", json()));
        if (const auto l = doc->find("level"); l != doc->end() && l->is_number()) p.level = l->get<int>();  // (ponytail: an int provider's object is level 1)
    } else {
        names(doc->value("enchantments", json()));
        if (p.type == "by_cost_with_difficulty") {
            p.minCost = doc->value("min_cost", 1);
            p.maxCost = doc->value("max_cost_span", 0);
        } else if (const auto cost = doc->find("cost"); cost != doc->end()) {
            if (cost->is_number()) p.minCost = p.maxCost = cost->get<int>();
            else if (cost->is_object()) p.minCost = cost->value("min_inclusive", 1), p.maxCost = cost->value("max_inclusive", p.minCost);
        }
    }
    auto changed = std::const_pointer_cast<Enchantments>(made);
    changed->spawnGear_ = std::move(p);
    return changed;
}

std::optional<std::vector<Enchantments::Pick>> Enchantments::spawnGear(worldgen::RandomSource& random, const ItemStack& stack, float special) const {
    if (!spawnGear_) return std::nullopt;
    const Provider& p = *spawnGear_;
    if (p.type == "single") {  // (SingleEnchantment: whatever the item, at a level the enchantment has)
        const EnchantmentDef* d = p.pool.empty() ? nullptr : find(p.pool.front());
        return d == nullptr ? std::vector<Pick>{} : std::vector<Pick>{{d, std::clamp(p.level, 1, d->maxLevel)}};
    }
    const int top = p.type == "by_cost_with_difficulty" ? p.minCost + static_cast<int>(special * static_cast<float>(p.maxCost)) : p.maxCost;
    return select(random, stack, random.nextIntBetweenInclusive(p.minCost, std::max(p.minCost, top)), p.pool);
}

std::shared_ptr<const Enchantments> Enchantments::make(std::vector<EnchantmentDef> defs, std::vector<std::string> table) {
    auto e = std::make_shared<Enchantments>();
    std::sort(defs.begin(), defs.end(), [](const EnchantmentDef& a, const EnchantmentDef& b) { return a.id < b.id; });
    e->defs_ = std::move(defs);
    e->table_ = std::move(table);
    return e;
}

const EnchantmentDef* Enchantments::find(std::string_view id) const {
    const auto it = std::lower_bound(defs_.begin(), defs_.end(), id, [](const EnchantmentDef& d, std::string_view v) { return d.id < v; });
    return it != defs_.end() && it->id == id ? &*it : nullptr;
}

bool Enchantments::compatible(const EnchantmentDef& a, const EnchantmentDef& b) {
    if (a.id == b.id) return false;
    return std::find(a.exclusive.begin(), a.exclusive.end(), b.id) == a.exclusive.end() && std::find(b.exclusive.begin(), b.exclusive.end(), a.id) == b.exclusive.end();
}

int Enchantments::tableCost(worldgen::RandomSource& random, int slot, int bookshelves, const ItemStack& stack) {
    if (stack.isEmpty() || stack.type().enchantability <= 0) return 0;
    bookshelves = std::min(bookshelves, 15);
    const int a = random.nextInt(8);
    const int b = random.nextInt(bookshelves + 1);  // (two draws: never in one expression)
    const int i = a + 1 + (bookshelves >> 1) + b;
    if (slot == 0) return std::max(i / 3, 1);
    return slot == 1 ? i * 2 / 3 + 1 : std::max(i, bookshelves * 2);
}

std::vector<Enchantments::Pick> Enchantments::select(worldgen::RandomSource& random, const ItemStack& stack, int level) const {
    return select(random, stack, level, table_);
}

std::vector<Enchantments::Pick> Enchantments::select(worldgen::RandomSource& random, const ItemStack& stack, int level, const std::vector<std::string>& pool) const {
    std::vector<Pick> picked;
    const int enchantability = stack.type().enchantability;
    if (enchantability <= 0) return picked;
    const int r1 = random.nextInt(enchantability / 4 + 1);
    const int r2 = random.nextInt(enchantability / 4 + 1);
    level += 1 + r1 + r2;
    const float f1 = random.nextFloat();
    const float f2 = random.nextFloat();
    const float f = (f1 + f2 - 1.0f) * 0.15f;
    const float scaled = static_cast<float>(level) + static_cast<float>(level) * f;
    level = std::max(1, static_cast<int>(std::floor(scaled + 0.5f)));  // (Math.round(float))
    // getAvailableEnchantmentResults: each table enchantment the item takes, at the highest level whose costs hold this level.
    const bool book = stack.type().name == "book";
    std::vector<Pick> available;
    for (const std::string& id : pool) {
        const EnchantmentDef* d = find(id);
        if (d == nullptr || !(book || d->isPrimary(stack.item))) continue;
        for (int l = d->maxLevel; l >= 1; --l) {
            if (level >= d->minCost(l) && level <= d->maxCost(l)) {
                available.emplace_back(d, l);
                break;
            }
        }
    }
    const auto weighted = [&]() -> std::optional<Pick> {  // WeightedRandom.getRandomItem
        int total = 0;
        for (const Pick& p : available) total += p.first->weight;
        if (total <= 0) return std::nullopt;
        int n = random.nextInt(total);
        for (const Pick& p : available) {
            n -= p.first->weight;
            if (n < 0) return p;
        }
        return std::nullopt;
    };
    if (available.empty()) return picked;
    if (const auto p = weighted()) picked.push_back(*p);
    while (random.nextInt(50) <= level) {
        if (!picked.empty()) {
            const EnchantmentDef& last = *picked.back().first;
            std::erase_if(available, [&](const Pick& p) { return !compatible(last, *p.first); });
        }
        if (available.empty()) break;
        if (const auto p = weighted()) picked.push_back(*p);
        level /= 2;
    }
    return picked;
}

std::vector<Enchantments::Pick> Enchantments::tableList(std::int32_t seed, const ItemStack& stack, int slot, int cost, int* clue) const {
    worldgen::LegacyRandomSource random(static_cast<std::int64_t>(seed) + slot);
    std::vector<Pick> list = select(random, stack, cost);
    if (stack.type().name == "book" && list.size() > 1) list.erase(list.begin() + random.nextInt(static_cast<int>(list.size())));
    if (clue != nullptr && !list.empty()) *clue = random.nextInt(static_cast<int>(list.size()));
    return list;
}

namespace {
std::mutex g_mutex;
std::shared_ptr<const Enchantments> g_enchantments;
}  // namespace

void installEnchantments(std::shared_ptr<const Enchantments> e) {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_enchantments = std::move(e);
}

std::shared_ptr<const Enchantments> currentEnchantments() {
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_enchantments;
}

int grindstoneWorth(const Enchantments& all, const ItemStack& stack) {
    int sum = 0;
    for (const bool stored : {false, true}) {
        for (const auto& [id, level] : enchantmentList(stack, stored)) {
            const EnchantmentDef* def = id.ends_with("_curse") ? nullptr : all.find(id);
            if (def != nullptr) sum += def->minCost(level);
        }
    }
    return sum;
}

}  // namespace falcon
