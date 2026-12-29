#include "falcon/assets/data_packs.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/random_sequences.hpp"

#include "falcon/world/item_registry.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>

namespace falcon {

using json = nlohmann::json;

namespace {

std::string withoutNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

std::shared_ptr<json> readJson(const std::filesystem::path& file) {
    const auto text = datapacks::read(file);
    if (!text) return nullptr;
    auto doc = std::make_shared<json>(json::parse(*text, nullptr, /*allow_exceptions=*/false));
    if (doc->is_discarded()) return nullptr;
    return doc;
}

bool endsWith(const std::string& s, const char* suffix) {
    const std::size_t n = std::char_traits<char>::length(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

}  // namespace

struct BlockLoot::Context {
    Block block;
    const ItemStack& tool;
    std::mt19937& random;
    worldgen::RandomSource* sequence = nullptr;  // an entity's table's random_sequence: every draw is its stream's (else `random`)
    int depth = 0;  // nested loot_table entries
    bool openWater = false;  // a fishing hook's in_open_water
    int luck = 0;            // LootContext.getLuck
    const EntityKill* kill = nullptr;  // an entity's death (entity tables)
    const std::array<int, 3>* at = nullptr;  // where it happens (ORIGIN)
    float blast = 0.0f;                      // EXPLOSION_RADIUS (0: no explosion, or one that thins nothing)
    [[nodiscard]] float unit() { return sequence != nullptr ? sequence->nextFloat() : std::uniform_real_distribution<float>(0.0f, 1.0f)(random); }
    [[nodiscard]] int between(int lo, int hi) {  // (Mth.randomBetweenInclusive)
        if (hi <= lo) return lo;
        return sequence != nullptr ? sequence->nextIntBetweenInclusive(lo, hi) : std::uniform_int_distribution<int>(lo, hi)(random);
    }
};

BlockLoot::BlockLoot(std::filesystem::path dataRoot, const BlockRegistry& registry) : root_(std::move(dataRoot)), registry_(registry) {}
BlockLoot::~BlockLoot() = default;

const json* BlockLoot::table(const std::string& path) const {
    auto it = tables_.find(path);
    if (it == tables_.end()) {
        const std::filesystem::path file = std::filesystem::path("data") / "minecraft" / "loot_table" / (path + ".json");
        std::error_code ec;
        it = tables_.emplace(path, readJson((!pack.empty() && std::filesystem::exists(pack / file, ec) ? pack : root_) / file)).first;
    }
    return it->second.get();
}

const json* BlockLoot::instrumentTag(const std::string& name) const {
    const std::string key = "#instrument/" + name;  // (kept with the predicates: no predicate's id starts with #)
    auto it = predicates_.find(key);
    if (it == predicates_.end()) it = predicates_.emplace(key, readJson(root_ / "data" / "minecraft" / "tags" / "instrument" / (name + ".json"))).first;
    const auto values = it->second ? it->second->find("values") : json::iterator{};
    return it->second && values != it->second->end() && values->is_array() ? &*values : nullptr;
}

const json* BlockLoot::predicate(const std::string& id) const {
    const std::string path = withoutNamespace(id);
    auto it = predicates_.find(path);
    if (it == predicates_.end()) it = predicates_.emplace(path, readJson(root_ / "data" / "minecraft" / "predicate" / (path + ".json"))).first;
    return it->second.get();
}

// A number, or {"type": "ns:uniform" | "constant" | "binomial", ...}: the whole number it stands for this time.
int BlockLoot::sampleCount(const json& provider, Context& c) const {
    if (provider.is_number()) return static_cast<int>(provider.get<double>());
    if (!provider.is_object()) return 1;
    const std::string type = withoutNamespace(provider.value("type", std::string("constant")));
    const auto number = [&](const char* key, int fallback) {
        const auto it = provider.find(key);
        return it != provider.end() ? sampleCount(*it, c) : fallback;
    };
    if (type == "uniform") return c.between(number("min", 0), number("max", 0));
    if (type == "binomial") {
        const int n = number("n", 1);
        const double p = provider.value("p", 0.5);
        int hits = 0;
        for (int i = 0; i < n; ++i) hits += c.unit() < static_cast<float>(p) ? 1 : 0;
        return hits;
    }
    return number("value", 1);
}

bool BlockLoot::allMet(const json& holder, const char* key, Context& c) const {
    const auto it = holder.find(key);
    return it == holder.end() || met(*it, c);
}

// LocationCheck: the block (its kind and state) and the biome at the place, moved by the offsets. A property not known here counts as met.
bool BlockLoot::locationMatches(const json& condition, const Context& c) const {
    const auto pred = condition.find("predicate");
    if (c.at == nullptr || pred == condition.end() || !pred->is_object()) return true;
    const int x = (*c.at)[0] + condition.value("offsetX", 0), y = (*c.at)[1] + condition.value("offsetY", 0), z = (*c.at)[2] + condition.value("offsetZ", 0);
    const auto names = [](const json& one, const std::string& have) {
        const auto same = [&](const json& n) { return n.is_string() && withoutNamespace(n.get<std::string>()) == have; };
        return one.is_array() ? std::any_of(one.begin(), one.end(), same) : same(one);
    };
    if (const auto biomes = pred->find("biomes"); biomes != pred->end() && biomeAt && !names(*biomes, withoutNamespace(biomeAt(x, y, z)))) return false;
    if (const auto block = pred->find("block"); block != pred->end() && block->is_object() && blockAt) {
        const Block here = blockAt(x, y, z);
        if (const auto blocks = block->find("blocks"); blocks != block->end() && !names(*blocks, registry_.type(here).name)) return false;
        if (const auto state = block->find("state"); state != block->end() && state->is_object()) {
            for (const auto& [key, wanted] : state->items()) {
                if (wanted.is_string() && registry_.get(here, key) != wanted.get<std::string>()) return false;
            }
        }
    }
    return true;
}

bool BlockLoot::met(const json& condition, Context& c, int depth) const {
    if (depth > 12) return true;
    if (condition.is_string()) {  // the id of a predicate file, such as ns:tool/can_shear
        const json* named = predicate(condition.get<std::string>());
        return named == nullptr || met(*named, c, depth + 1);
    }
    if (condition.is_array()) {
        return std::all_of(condition.begin(), condition.end(), [&](const json& term) { return met(term, c, depth + 1); });
    }
    if (!condition.is_object()) return true;
    const std::string type = withoutNamespace(condition.value("type", std::string()));
    if (type == "all_of" || type == "any_of") {
        const auto terms = condition.find("terms");
        if (terms == condition.end() || !terms->is_array()) return true;
        if (type == "all_of") return std::all_of(terms->begin(), terms->end(), [&](const json& t) { return met(t, c, depth + 1); });
        return std::any_of(terms->begin(), terms->end(), [&](const json& t) { return met(t, c, depth + 1); });
    }
    if (type == "inverted") {
        const auto term = condition.find("term");
        return term != condition.end() && !met(*term, c, depth + 1);
    }
    if (type == "random_chance") {
        const auto chance = condition.find("chance");
        const float p = chance == condition.end() ? 1.0f : chance->is_number() ? chance->get<float>() : static_cast<float>(sampleCount(*chance, c));
        return c.unit() < p;
    }
    if (type == "table_bonus") {  // chances by the tool's level of the enchantment (fortune: saplings, apples, flint)
        const auto chances = condition.find("chances");
        if (chances == condition.end() || !chances->is_array() || chances->empty()) return true;
        const int level = enchantmentLevel(c.tool, withoutNamespace(condition.value("enchantment", std::string())));
        return c.unit() < (*chances)[static_cast<std::size_t>(std::min<int>(level, static_cast<int>(chances->size()) - 1))].get<float>();
    }
    if (type == "match_block") {
        const auto blocks = condition.find("blocks");
        if (blocks != condition.end()) {
            const std::string name = registry_.type(c.block).name;
            bool found = false;
            if (blocks->is_string()) found = withoutNamespace(blocks->get<std::string>()) == name;
            else if (blocks->is_array()) found = std::any_of(blocks->begin(), blocks->end(), [&](const json& b) { return b.is_string() && withoutNamespace(b.get<std::string>()) == name; });
            if (!found) return false;
        }
        const auto state = condition.find("state");
        if (state != condition.end() && state->is_object()) {
            for (const auto& [key, wanted] : state->items()) {
                const std::string_view have = registry_.get(c.block, key);
                if (wanted.is_string()) {
                    if (have != wanted.get<std::string>()) return false;
                } else if (wanted.is_boolean()) {
                    if (have != (wanted.get<bool>() ? "true" : "false")) return false;
                } else if (wanted.is_object()) {  // {"min": 2, "max": 7}
                    const int value = std::atoi(std::string(have).c_str());
                    if (wanted.contains("min") && value < wanted["min"].get<int>()) return false;
                    if (wanted.contains("max") && value > wanted["max"].get<int>()) return false;
                }
            }
        }
        return true;
    }
    if (type == "match_tool") {
        const auto pred = condition.find("predicate");
        if (pred == condition.end() || !pred->is_object()) return true;
        if (const auto preds = pred->find("predicates"); preds != pred->end() && preds->is_object()) {  // (the tool's components: its enchantments)
            for (const auto& [key, value] : preds->items()) {
                if (withoutNamespace(key) != "enchantments" || !value.is_array()) return false;  // (other component predicates: not known here)
                for (const json& e : value) {
                    const std::string id = e.contains("enchantments") && e["enchantments"].is_string() ? withoutNamespace(e["enchantments"].get<std::string>()) : std::string();
                    const int level = id.empty() ? 0 : enchantmentLevel(c.tool, id);
                    int lo = 1, hi = 255;
                    if (const auto l = e.find("levels"); l != e.end()) {
                        if (l->is_number()) lo = hi = l->get<int>();
                        else if (l->is_object()) lo = l->value("min", 1), hi = l->value("max", 255);
                    }
                    if (level < lo || level > hi) return false;
                }
            }
        }
        const auto items = pred->find("items");
        if (items == pred->end()) return !c.tool.isEmpty();
        if (c.tool.isEmpty()) return false;
        const std::string tool = c.tool.type().name;
        const auto matches = [&](const std::string& wanted) {
            if (wanted.rfind("#", 0) == 0) {  // the tool tags that block loot asks about
                const std::string tag = withoutNamespace(wanted.substr(1));
                return (tag == "pickaxes" && endsWith(tool, "_pickaxe")) || (tag == "axes" && endsWith(tool, "_axe")) || (tag == "shovels" && endsWith(tool, "_shovel")) ||
                       (tag == "hoes" && endsWith(tool, "_hoe")) || (tag == "swords" && endsWith(tool, "_sword"));
            }
            return withoutNamespace(wanted) == tool;
        };
        if (items->is_string()) return matches(items->get<std::string>());
        if (items->is_array()) return std::any_of(items->begin(), items->end(), [&](const json& i) { return i.is_string() && matches(i.get<std::string>()); });
        return true;
    }
    if (type == "enchantment_active_check") return false;
    if (type == "killed_by_player") return c.kill == nullptr || c.kill->byPlayer;
    if (type == "random_chance_with_enchanted_bonus") {  // the killer's looting level: the enchanted chance (a level-based value), else the plain one
        const int level = c.kill != nullptr ? c.kill->looting : 0;
        float chance = condition.value("unenchanted_chance", 0.0f);
        if (level > 0) {
            if (const auto e = condition.find("enchanted_chance"); e != condition.end()) {
                if (e->is_number()) chance = e->get<float>();
                else if (e->is_object()) chance = e->value("base", 0.0f) + e->value("per_level_above_first", 0.0f) * static_cast<float>(level - 1);
            }
        }
        return c.unit() < chance;
    }
    if (type == "entity_properties") {
        if (c.kill == nullptr) return condition.dump().find("fishing_hook") != std::string::npos && c.openWater;  // (the treasure's)
        const EntityKill& k = *c.kill;
        const std::string who = condition.value("entity", std::string("this"));
        const json pred = condition.contains("predicate") && condition["predicate"].is_object() ? condition["predicate"] : json::object();
        const auto typeIs = [](const std::string& have, const std::string& wanted) {
            if (wanted == "#minecraft:skeletons") return have == "skeleton" || have == "stray" || have == "wither_skeleton" || have == "bogged" || have == "parched";
            return withoutNamespace(wanted) == have;
        };
        for (const auto& [rawKey, value] : pred.items()) {
            const std::string key = withoutNamespace(rawKey);
            if (who != "this") {  // the killer: its type, or its weapon's enchantments (#smelts_loot)
                if (key == "entity_type" && value.is_string() && !typeIs(k.attacker, value.get<std::string>())) return false;
                if (key == "equipment" && !(value.dump().find("smelts_loot") != std::string::npos && k.smelts)) return false;
                if (key != "entity_type" && key != "equipment") return false;
                continue;
            }
            if (key == "flags") {
                if (value.contains("is_on_fire") && value["is_on_fire"].get<bool>() != k.onFire) return false;
                if (value.contains("is_baby") && value["is_baby"].get<bool>() != k.baby) return false;
            } else if (key == "vehicle") {
                const std::string wanted = value.value("minecraft:entity_type", std::string());
                if (k.vehicle.empty() || !typeIs(k.vehicle, wanted)) return false;
            } else if (key == "type_specific/cube_mob") {
                const json& sz = value["size"];
                if (sz.is_number() && k.size != sz.get<int>()) return false;
                if (sz.is_object() && ((sz.contains("min") && k.size < sz["min"].get<int>()) || (sz.contains("max") && k.size > sz["max"].get<int>()))) return false;
            } else if (key == "type_specific/raider") {
                if (value.value("is_captain", false) != k.captain) return false;
            } else if (key == "type_specific/sheep") {
                if (value.contains("sheared") && value["sheared"].get<bool>() != k.sheared) return false;
            } else if (key == "components") {
                for (const auto& [ck, cv] : value.items()) {
                    if (withoutNamespace(ck) != "sheep/color" || !cv.is_string() || withoutNamespace(cv.get<std::string>()) != k.sheepColor) return false;
                }
            } else {
                return false;  // (a property not known here)
            }
        }
        return true;
    }
    if (type == "damage_source_properties") {  // only the killer's type is known (a frog and its variant); lightning and fireballs are not
        if (c.kill == nullptr) return false;
        const json pred = condition.value("predicate", json::object());
        const auto source = pred.find("source_entity");
        if (source == pred.end() || pred.contains("direct_entity") || pred.contains("tags")) return false;
        for (const auto& [rawKey, value] : source->items()) {
            const std::string key = withoutNamespace(rawKey);
            if (key == "entity_type" && (!value.is_string() || withoutNamespace(value.get<std::string>()) != c.kill->attacker)) return false;
            if (key == "components") {
                for (const auto& [ck, cv] : value.items()) {
                    if (withoutNamespace(ck) != "frog/variant" || !cv.is_string() || withoutNamespace(cv.get<std::string>()) != c.kill->frogVariant) return false;
                }
            }
            if (key != "entity_type" && key != "components") return false;
        }
        return true;
    }
    if (type == "survives_explosion") return c.blast <= 0.0f || c.unit() <= 1.0f / c.blast;
    if (type == "location_check") return locationMatches(condition, c);
    return true;  // (what is not known)
}

void BlockLoot::applyModifiers(const json& modifiers, Context& c, ItemStack& stack) const {
    if (!modifiers.is_array()) return;
    for (const json& m : modifiers) {
        if (!m.is_object() || !allMet(m, "condition", c)) continue;
        const std::string type = withoutNamespace(m.value("type", std::string()));
        if (type == "set_count") {
            const auto count = m.find("count");
            if (count == m.end()) continue;
            const int n = sampleCount(*count, c);
            stack.count = m.value("add", false) ? stack.count + n : n;
        } else if (type == "limit_count") {
            if (const auto limit = m.find("limit"); limit != m.end() && limit->is_object()) {
                if (limit->contains("min")) stack.count = std::max(stack.count, sampleCount((*limit)["min"], c));
                if (limit->contains("max")) stack.count = std::min(stack.count, sampleCount((*limit)["max"], c));
            }
        } else if (type == "apply_bonus") {  // ApplyBonusCount: the fortune formulas at the tool's level
            const std::string formula = withoutNamespace(m.value("formula", std::string()));
            const json parameters = m.contains("parameters") && m["parameters"].is_object() ? m["parameters"] : json::object();
            const int level = enchantmentLevel(c.tool, withoutNamespace(m.value("enchantment", std::string("minecraft:fortune"))));
            if (formula == "binomial_with_bonus_count") {
                const int extra = parameters.value("extra", 0);
                const float probability = parameters.value("probability", 0.5f);
                for (int i = 0; i < extra + level; ++i) stack.count += c.unit() < probability ? 1 : 0;
            } else if (formula == "uniform_bonus_count") {
                if (level > 0) stack.count += c.between(0, parameters.value("bonusMultiplier", 1) * level);
            } else if (formula == "ore_drops" && level > 0) {
                const int bonus = std::max(0, c.between(0, level + 1) - 1);
                stack.count *= bonus + 1;
            }
        }
        else if (type == "enchanted_count_increase") {  // EnchantedCountIncreaseFunction: the killer's looting times the count, rounded; capped by `limit`
            const int level = c.kill != nullptr ? c.kill->looting : 0;
            if (level <= 0) continue;
            float n = 0.0f;
            if (const auto& cnt = m["count"]; cnt.is_number()) n = cnt.get<float>();
            else if (cnt.is_object()) n = cnt.value("min", 0.0f) + c.unit() * (cnt.value("max", 0.0f) - cnt.value("min", 0.0f));
            stack.count += static_cast<int>(std::lround(n * static_cast<float>(level)));
            if (const int limit = m.value("limit", 0); limit > 0) stack.count = std::min(stack.count, limit);
        } else if (type == "furnace_smelt") {  // (the meats and fish the entity tables smelt)
            static const char* const kRaw[][2] = {{"beef", "cooked_beef"}, {"porkchop", "cooked_porkchop"}, {"chicken", "cooked_chicken"}, {"mutton", "cooked_mutton"},
                                                  {"rabbit", "cooked_rabbit"}, {"cod", "cooked_cod"}, {"salmon", "cooked_salmon"}};
            for (const auto& [raw, cooked] : kRaw) {
                if (stack.type().name != raw) continue;
                if (const auto it = itemRegistry().find(cooked)) stack.item = *it;
                break;
            }
        } else if (type == "set_potion") {
            stack.components = "[potion_contents=\"" + m.value("id", std::string()) + "\"]";
        } else if (type == "explosion_decay") {  // ApplyExplosionDecay: each item by itself
            if (c.blast <= 0.0f) continue;
            int kept = 0;
            for (int i = 0; i < stack.count; ++i) kept += c.unit() <= 1.0f / c.blast ? 1 : 0;
            stack.count = kept;
        } else if (type == "set_instrument") {  // SetInstrumentFunction: one of the tag's at random
            std::string tag = withoutNamespace(m.value("options", std::string()).erase(0, 1));
            const json* values = instrumentTag(tag);
            if (values == nullptr || values->empty()) continue;
            stack.components = editComponents(stack.components, {}, "instrument", "\"" + (*values)[static_cast<std::size_t>(c.between(0, static_cast<int>(values->size()) - 1))].get<std::string>() + "\"");
        } else if (type == "copy_state") {  // CopyBlockState: the block's own properties go onto the item (a hive's honey, a statue's pose)
            std::string state;
            for (const json& p : m.value("properties", json::array())) {
                const std::string key = p.get<std::string>();
                if (const std::string_view v = registry_.get(c.block, key); !v.empty()) state += (state.empty() ? "" : ",") + key + ":\"" + std::string(v) + "\"";
            }
            if (!state.empty()) stack.components = editComponents(stack.components, {}, "block_state", "{" + state + "}");
        } else if (type == "set_name") {  // SetNameFunction: a translated name of its own (an abandoned camp's maps)
            if (const auto n = m.find("name"); n != m.end()) stack.components = editComponents(stack.components, {}, withoutNamespace(m.value("target", std::string("custom_name"))).c_str(), n->dump());
        } else if (type == "set_components") {
            // (named: a range-for lets go of what a temporary's items() walk over, and a chest with such an item ended the game)
            const json components = m.value("components", json::object());
            for (const auto& [key, value] : components.items()) stack.components = editComponents(stack.components, {}, withoutNamespace(key), value.dump());
        } else if (type == "set_enchantments") {
            std::vector<std::pair<std::string, int>> list;
            const json enchantments = m.value("enchantments", json::object());
            for (const auto& [key, value] : enchantments.items()) list.emplace_back(withoutNamespace(key), sampleCount(value, c));
            setEnchantments(stack, list, false);
        } else if (type == "set_ominous_bottle_amplifier") {
            stack.components = "[ominous_bottle_amplifier=" + std::to_string(sampleCount(m["amplifier"], c)) + "]";
        }
        else if (type == "exploration_map" && (!exploreMap || !exploreMap(stack, m))) stack.count = 0;
        else if (type == "set_damage" && stack.isDamageable()) {  // SetItemDamageFunction: the fraction of its durability left
            const auto& d = m["damage"];
            float left = 1.0f;
            if (d.is_number()) left = d.get<float>();
            else if (d.is_object()) left = d.value("min", 0.0f) + c.unit() * (d.value("max", 1.0f) - d.value("min", 0.0f));
            stack.damage = std::clamp(static_cast<int>(std::floor((1.0f - left) * static_cast<float>(stack.maxDamage()))), 0, stack.maxDamage() - 1);
        } else if ((type == "enchant_with_levels" || type == "enchant_randomly") && currentEnchantments()) {
            // EnchantWithLevelsFunction (EnchantmentHelper.enchantItem at the levels) / EnchantRandomlyFunction (one that fits, at a random
            // level). A book becomes an enchanted book. ponytail: the enchanting table's enchantments stand in for the options tag.
            const auto& all = *currentEnchantments();
            const bool book = stack.type().name == "book";
            std::vector<std::pair<std::string, int>> list;
            if (type == "enchant_with_levels") {
                const json& lv = m["levels"];
                const int levels = lv.is_number() ? lv.get<int>() : sampleCount(lv, c);
                std::int64_t seed = 0;  // (a stream of its own from two draws, in order, unless the table has a sequence)
                if (c.sequence == nullptr) {
                    const std::uint64_t hi = c.random();
                    const std::uint64_t lo = c.random();
                    seed = static_cast<std::int64_t>(hi << 32 | lo);
                }
                worldgen::XoroshiroRandomSource own(seed);
                worldgen::RandomSource& random = c.sequence != nullptr ? *c.sequence : own;
                for (const auto& [def, level] : all.select(random, stack, levels)) list.emplace_back(def->id, level);
            } else {
                std::vector<const EnchantmentDef*> fits;
                for (const std::string& id : all.tableOrder()) {
                    if (const EnchantmentDef* d = all.find(id); d != nullptr && (book || d->supports(stack.item))) fits.push_back(d);
                }
                if (!fits.empty()) {
                    const EnchantmentDef* d = fits[static_cast<std::size_t>(c.between(0, static_cast<int>(fits.size()) - 1))];
                    list.emplace_back(d->id, c.between(1, d->maxLevel));
                }
            }
            if (list.empty()) continue;
            if (book) {
                if (const auto enchanted = itemRegistry().find("enchanted_book")) stack.item = *enchanted;
            }
            setEnchantments(stack, list, book);
        }
        // copy_components: the block entity's, which whoever breaks the block puts on (GameSession::collectDrop)
    }
}

void BlockLoot::runEntry(const json& entry, Context& c, std::vector<ItemStack>& out, bool conditionsChecked) const {
    if (!entry.is_object() || (!conditionsChecked && !allMet(entry, "condition", c))) return;  // (a condition with a chance in it is rolled once, by whoever checks it first)
    const std::string type = withoutNamespace(entry.value("type", std::string()));
    const auto children = entry.find("children");
    if (type == "alternatives") {  // the first child whose conditions hold
        if (children == entry.end() || !children->is_array()) return;
        for (const json& child : *children) {
            if (child.is_object() && allMet(child, "condition", c)) {
                runEntry(child, c, out, true);
                return;
            }
        }
    } else if (type == "group") {
        if (children != entry.end() && children->is_array()) {
            for (const json& child : *children) runEntry(child, c, out);
        }
    } else if (type == "sequence") {
        if (children != entry.end() && children->is_array()) {
            for (const json& child : *children) {
                if (!child.is_object() || !allMet(child, "condition", c)) return;
                runEntry(child, c, out, true);
            }
        }
    } else if (type == "item") {
        const auto item = itemRegistry().find(entry.value("name", std::string()));
        if (!item || *item == Item::Air) return;
        ItemStack stack(*item, 1);
        if (const auto modifiers = entry.find("modifier"); modifiers != entry.end()) applyModifiers(*modifiers, c, stack);
        if (stack.count > 0) out.push_back(std::move(stack));
    } else if (type == "loot_table") {  // another table rolled in its place (the trial chambers' rewards), by its name or written out here
        const auto value = entry.find("value");
        if (value == entry.end() || c.depth >= 8) return;
        if (const json* nested = value->is_object() ? &*value : value->is_string() ? table(withoutNamespace(value->get<std::string>())) : nullptr) {
            ++c.depth;
            for (ItemStack& s : roll(*nested, c)) out.push_back(std::move(s));
            --c.depth;
        }
    }
    // empty, tag, dynamic: nothing a bare block or a chest gives
}

void BlockLoot::modify(const json& modifier, ItemStack& stack, std::mt19937& random, const std::array<int, 3>* at) const {
    const ItemStack tool;
    Context c{Block::Air, tool, random};
    c.at = at;
    applyModifiers(modifier.is_array() ? modifier : json::array({modifier}), c, stack);
}

std::vector<ItemStack> BlockLoot::drops(Block block, const ItemStack& tool, std::mt19937& random, const std::array<int, 3>* at, float blast) const {
    const json* doc = table("blocks/" + registry_.type(block).name);
    if (doc == nullptr) return {};
    Context c{block, tool, random};
    c.at = at;
    c.blast = blast;
    return roll(*doc, c);
}

std::vector<ItemStack> BlockLoot::rollTable(const std::string& name, std::mt19937& random, bool openWater, int luck, const std::array<int, 3>* at) const {
    const json* doc = table(name);
    if (doc == nullptr) return {};
    const ItemStack noTool;
    Context c{Block{}, noTool, random};
    c.openWater = openWater;
    c.luck = luck;
    c.at = at;
    return roll(*doc, c);
}

std::vector<ItemStack> BlockLoot::entityDrops(const std::string& name, const EntityKill& kill, std::mt19937& random, RandomSequences* sequences) const {
    const json* doc = table(name);
    if (doc == nullptr) return {};
    const ItemStack noTool;
    Context c{Block{}, noTool, random};
    c.kill = &kill;
    // ponytail: the death loot seed (DeathLootTableSeed, a /execute-style setting) is not kept, so only the table's own sequence applies.
    // Nested tables (a sheep's colour) keep this one, as the game's context does.
    const std::string sequence = doc->value("random_sequence", std::string());
    if (sequences != nullptr && !sequence.empty()) c.sequence = &sequences->get(sequence);
    return roll(*doc, c);
}

std::vector<ItemStack> BlockLoot::containerLoot(const std::string& name, int slots, std::mt19937& random, const std::array<int, 3>* at) const {
    std::vector<ItemStack> out(static_cast<std::size_t>(std::max(0, slots)));
    const json* doc = table(name);
    if (doc == nullptr || slots <= 0) return out;
    const ItemStack noTool;
    Context c{Block{}, noTool, random};
    c.at = at;
    std::vector<ItemStack> items;
    for (ItemStack& s : roll(*doc, c)) {  // (getRandomItems: a stack bigger than the item allows comes out as several)
        while (s.count > s.maxStackSize()) items.push_back(s.split(s.maxStackSize()));
        if (!s.isEmpty()) items.push_back(std::move(s));
    }
    // shuffleAndSplitItems: while there are free slots, a random stack of more than one is cut at a random point and the pieces go back.
    std::vector<ItemStack> splittable;
    std::erase_if(items, [&](ItemStack& s) {
        if (s.count <= 1) return false;
        splittable.push_back(std::move(s));
        return true;
    });
    while (slots - static_cast<int>(items.size() + splittable.size()) > 0 && !splittable.empty()) {
        const std::size_t pick = static_cast<std::size_t>(c.between(0, static_cast<int>(splittable.size()) - 1));
        ItemStack s = std::move(splittable[pick]);
        splittable.erase(splittable.begin() + static_cast<std::ptrdiff_t>(pick));
        ItemStack piece = s.split(c.between(1, s.count / 2));
        for (ItemStack* part : {&s, &piece}) {
            const bool again = part->count > 1 && c.between(0, 1) == 1;
            (again ? splittable : items).push_back(std::move(*part));
        }
    }
    for (ItemStack& s : splittable) items.push_back(std::move(s));
    std::shuffle(items.begin(), items.end(), random);
    std::vector<int> free(static_cast<std::size_t>(slots));
    for (int i = 0; i < slots; ++i) free[static_cast<std::size_t>(i)] = i;
    std::shuffle(free.begin(), free.end(), random);
    for (ItemStack& s : items) {
        if (free.empty()) break;  // (the game logs that it ran out of room)
        out[static_cast<std::size_t>(free.back())] = std::move(s);
        free.pop_back();
    }
    return out;
}

std::vector<ItemStack> BlockLoot::roll(const json& doc, Context& c) const {
    std::vector<ItemStack> out;
    if (!doc.is_object()) return out;
    const auto pools = doc.find("pools");
    if (pools == doc.end() || !pools->is_array()) return out;
    for (const json& pool : *pools) {
        if (!pool.is_object() || !allMet(pool, "condition", c)) continue;
        const auto entries = pool.find("entries");
        if (entries == pool.end() || !entries->is_array()) continue;
        const auto rolls = pool.find("rolls");
        const int count = rolls == pool.end() ? 1 : sampleCount(*rolls, c);
        for (int roll = 0; roll < count; ++roll) {
            if (entries->size() == 1) {
                runEntry((*entries)[0], c, out);
                continue;
            }
            // Several entries: each roll picks one by weight (among those whose conditions hold).
            std::vector<const json*> candidates;
            int total = 0;
            // LootPoolSingletonContainer.getWeight: the weight plus the quality times the luck, rounded down, at least 0
            const auto weightOf = [&](const json& entry) { return std::max(0, static_cast<int>(std::floor(entry.value("weight", 1) + entry.value("quality", 0) * c.luck))); };
            for (const json& entry : *entries) {
                if (!entry.is_object() || !allMet(entry, "condition", c) || weightOf(entry) <= 0) continue;
                candidates.push_back(&entry);
                total += weightOf(entry);
            }
            if (candidates.empty()) continue;
            int pick = c.between(0, total - 1);
            for (const json* entry : candidates) {
                pick -= weightOf(*entry);
                if (pick < 0) {
                    runEntry(*entry, c, out, true);
                    break;
                }
            }
        }
    }
    return out;
}

}  // namespace falcon
