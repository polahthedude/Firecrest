#include "falcon/assets/data_packs.hpp"
#include "falcon/world/villager_trades.hpp"

#include "falcon/world/enchantments.hpp"
#include "falcon/worldgen/random.hpp"
#include "falcon/world/item_registry.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <optional>
#include <cmath>
#include <fstream>

namespace falcon {

namespace {

std::string strip(std::string s) { return s.rfind("minecraft:", 0) == 0 ? s.substr(10) : s; }

nlohmann::json readJson(const std::filesystem::path& p) {
    std::istringstream in = datapacks::open(p);
    return nlohmann::json::parse(in, nullptr, false);
}

// A file of the game's data, or the one an experiment's pack has in its place (`gPack`: null outside VillagerTrades).
const std::filesystem::path* gPack = nullptr;
std::filesystem::path dataFile(const std::filesystem::path& root, const std::filesystem::path& file) {
    std::error_code ec;
    if (gPack != nullptr && !gPack->empty() && std::filesystem::exists(*gPack / "data" / "minecraft" / file, ec)) return *gPack / "data" / "minecraft" / file;
    return root / "data" / "minecraft" / file;
}

ItemStack stackOf(const nlohmann::json& j) {
    if (!j.is_object()) return ItemStack();
    const auto item = itemRegistry().find(strip(j.value("id", std::string())));
    if (!item) return ItemStack();
    const auto c = j.find("count");
    return ItemStack(*item, c != j.end() && c->is_number() ? std::max(1, c->get<int>()) : 1);
}

// NumberProviders as ints (ConstantValue rounds; UniformGenerator is Mth.nextInt over its bounds; BinomialDistribution counts nextFloat
// below p over n tries; Sum adds its inputs), and as floats (UniformGenerator: Mth.randomBetween).
float sampleFloat(const nlohmann::json& p, worldgen::RandomSource& random);
int sampleInt(const nlohmann::json& p, worldgen::RandomSource& random) {
    if (p.is_number()) return static_cast<int>(std::lround(p.get<double>()));
    if (!p.is_object()) return 0;
    const std::string type = strip(p.value("type", std::string("minecraft:uniform")));
    if (type == "constant") return static_cast<int>(std::lround(p.value("value", 0.0)));
    if (type == "uniform") {
        const int lo = sampleInt(p.value("min", nlohmann::json(0)), random), hi = sampleInt(p.value("max", nlohmann::json(0)), random);
        return lo >= hi ? lo : lo + random.nextInt(hi - lo + 1);
    }
    if (type == "binomial") {
        const int n = sampleInt(p.value("n", nlohmann::json(0)), random);
        const float chance = sampleFloat(p.value("p", nlohmann::json(0.0)), random);
        int k = 0;
        for (int i = 0; i < n; ++i) k += random.nextFloat() < chance ? 1 : 0;
        return k;
    }
    if (type == "sum" || type == "add") {
        long long sum = 0;
        for (const auto& v : p.value("inputs", nlohmann::json::array())) sum += sampleInt(v, random);
        return static_cast<int>(std::clamp<long long>(sum, INT32_MIN, INT32_MAX));
    }
    return 0;
}

float sampleFloat(const nlohmann::json& p, worldgen::RandomSource& random) {
    if (p.is_number()) return p.get<float>();
    if (!p.is_object()) return 0.0f;
    const std::string type = strip(p.value("type", std::string("minecraft:uniform")));
    if (type == "constant") return p.value("value", 0.0f);
    if (type == "uniform") {
        const float lo = sampleFloat(p.value("min", nlohmann::json(0.0)), random), hi = sampleFloat(p.value("max", nlohmann::json(0.0)), random);
        return random.nextFloat() * (hi - lo) + lo;
    }
    return static_cast<float>(sampleInt(p, random));
}

// The values of a tag of the game's data (tags/<kind>/<tag>.json), tags in it followed in place.
void tagValues(const std::filesystem::path& root, const std::string& kind, const std::string& tag, std::vector<std::string>& out, int depth = 0) {
    if (depth > 8 || tag.find_first_of("\\.") != std::string::npos) return;
    const nlohmann::json doc = readJson(dataFile(root, std::filesystem::path("tags") / kind / (tag + ".json")));
    if (!doc.is_object() || !doc.contains("values")) return;
    for (const auto& v : doc["values"]) {
        const std::string name = v.is_string() ? v.get<std::string>() : v.value("id", std::string());
        if (name.rfind('#', 0) == 0) tagValues(root, kind, strip(name.substr(1)), out, depth + 1);
        else out.push_back(strip(name));
    }
}

// A modifier's "options": a #tag, one id or a list (none: `fallback`).
std::vector<std::string> optionsOf(const std::filesystem::path& root, const std::string& kind, const nlohmann::json& options, const std::vector<std::string>& fallback) {
    std::vector<std::string> out;
    if (options.is_string()) {
        const std::string o = options.get<std::string>();
        if (o.rfind('#', 0) == 0) tagValues(root, kind, strip(o.substr(1)), out);
        else out.push_back(strip(o));
    } else if (options.is_array()) {
        for (const auto& v : options) {
            if (v.is_string()) out.push_back(strip(v.get<std::string>()));
        }
    } else {
        out = fallback;
    }
    return out;
}

void enchantmentTag(const std::filesystem::path& root, const std::string& tag, std::vector<std::string>& out) { tagValues(root, "enchantment", tag, out); }

bool hasEnchantmentIn(const std::filesystem::path& root, const ItemStack& stack, const std::string& tag) {
    std::vector<std::string> ids;
    enchantmentTag(root, strip(tag.rfind('#', 0) == 0 ? tag.substr(1) : tag), ids);
    for (const bool stored : {true, false}) {
        for (const auto& [id, level] : enchantmentList(stack, stored)) {
            if (std::find(ids.begin(), ids.end(), strip(id)) != ids.end()) return true;
        }
    }
    return false;
}

// VillagerTrade.getOffer's given_item_modifier, in order, drawing from `random` as the loot functions do: enchant_with_levels (EnchantmentHelper
// .enchantItem; with include_additional_cost_component the levels are added to the price), enchant_randomly (one of its options the item
// takes, a level from 1 to the most, and 2 + r(5 + 10 level) + 3 level more to pay), set_random_dyes (that many nextInt(16) dyes mixed),
// set_potion / set_random_potion, set_stew_effect, exploration_map (done by the caller), filtered (its on_fail discards when the item no
// longer fits). False: discarded.
bool applyModifiers(const std::filesystem::path& root, const nlohmann::json& list, ItemStack& stack, int& added, worldgen::RandomSource& random) {
    const auto one = [&](const nlohmann::json& m) -> bool {
        const std::string type = strip(m.value("type", std::string()));
        if (type == "enchant_with_levels" || type == "enchant_randomly") {
            const auto all = currentEnchantments();
            if (!all) return true;
            const bool book = stack.type().name == "book";
            std::vector<std::pair<std::string, int>> picks;
            int cost = 0;
            if (type == "enchant_with_levels") {  // (its options are #on_traded_equipment: the enchanting table's)
                const int levels = sampleInt(m.value("levels", nlohmann::json(0)), random);
                for (const auto& [def, level] : all->select(random, stack, levels)) picks.emplace_back(def->id, level);
                cost = std::max(0, levels);
            } else {
                std::vector<const EnchantmentDef*> fits;
                for (const std::string& id : optionsOf(root, "enchantment", m.value("options", nlohmann::json()), all->tableOrder())) {
                    if (const EnchantmentDef* d = all->find(id); d != nullptr && (book || !m.value("only_compatible", true) || d->supports(stack.item))) fits.push_back(d);
                }
                if (fits.empty()) return true;
                const EnchantmentDef* d = fits[static_cast<std::size_t>(random.nextInt(static_cast<int>(fits.size())))];
                const int level = d->maxLevel <= 1 ? 1 : 1 + random.nextInt(d->maxLevel);
                picks.emplace_back(d->id, level);
                if (m.value("include_additional_cost_component", false)) cost = 2 + random.nextInt(5 + level * 10) + 3 * level;
            }
            if (picks.empty()) return true;
            if (book) {
                if (const auto enchanted = itemRegistry().find("enchanted_book")) stack.item = *enchanted;
            }
            setEnchantments(stack, picks, book);
            if (m.value("include_additional_cost_component", false)) added += cost;
            return true;
        }
        if (type == "set_random_dyes") {  // (SetRandomDyesFunction, then DyedItemColor.applyDyes: the dyes mixed as in dyeing)
            static const std::uint32_t kDye[16] = {0xF9FFFE, 0xF9801D, 0xC74EBD, 0x3AB3DA, 0xFED83D, 0x80C71F, 0xF38BAA, 0x474F52,
                                                   0x9D9D97, 0x169C9C, 0x8932B8, 0x3C44AA, 0x835432, 0x5E7C16, 0xB02E26, 0x1D1D21};
            const int n = sampleInt(m.value("number_of_dyes", nlohmann::json(1)), random);
            if (n <= 0) return true;
            int r = 0, g = 0, b = 0, peak = 0;
            for (int i = 0; i < n; ++i) {
                const std::uint32_t c = kDye[random.nextInt(16)];
                const int cr = static_cast<int>((c >> 16) & 0xFF), cg = static_cast<int>((c >> 8) & 0xFF), cb = static_cast<int>(c & 0xFF);
                r += cr, g += cg, b += cb, peak += std::max({cr, cg, cb});
            }
            r /= n, g /= n, b /= n;
            const double scale = static_cast<double>(peak / n) / std::max(1, std::max({r, g, b}));
            const int color = (static_cast<int>(r * scale) << 16) | (static_cast<int>(g * scale) << 8) | static_cast<int>(b * scale);
            stack.components = "[dyed_color=" + std::to_string(color) + "]";
            stack.count = 1;
            return true;
        }
        if (type == "set_potion" || type == "set_random_potion") {
            std::string potion = strip(m.value("id", std::string("water")));
            if (type == "set_random_potion") {
                const std::vector<std::string> options = optionsOf(root, "potion", m.value("options", nlohmann::json()), {});
                if (options.empty()) return true;
                potion = options[static_cast<std::size_t>(random.nextInt(static_cast<int>(options.size())))];
            }
            stack.components = "[potion_contents={potion:\"minecraft:" + potion + "\"}]";
            return true;
        }
        if (type == "set_stew_effect") {
            const auto e = m.find("effects");
            if (stack.type().name != "suspicious_stew" || e == m.end() || !e->is_array() || e->empty()) return true;
            const auto& pick = (*e)[static_cast<std::size_t>(random.nextInt(static_cast<int>(e->size())))];
            const std::string effect = pick.value("type", std::string());
            int ticks = sampleInt(pick.value("duration", nlohmann::json(160)), random);
            if (effect != "minecraft:saturation" && effect != "minecraft:instant_health" && effect != "minecraft:instant_damage") ticks *= 20;  // (not instantaneous)
            stack.components = "[suspicious_stew_effects=[{id:\"" + effect + "\",duration:" + std::to_string(ticks) + "}]]";
            return true;
        }
        if (type == "filtered") {  // (the item filter: still the item asked for, with what it should carry)
            const auto& f = m.value("item_filter", nlohmann::json::object());
            const std::string want = strip(f.value("items", std::string()));
            if (!want.empty() && stack.type().name != want) return false;
            if (const auto p = f.find("predicates"); p != f.end() && p->contains("minecraft:enchantments") && enchantmentList(stack, false).empty()) return false;
            if (const auto p = f.find("predicates"); p != f.end() && p->contains("minecraft:stored_enchantments") && enchantmentList(stack, true).empty()) return false;
            return true;
        }
        return true;
    };
    if (list.is_array()) {
        for (const auto& m : list) {
            if (!one(m)) return false;
        }
    } else if (list.is_object() && !one(list)) {
        return false;
    }
    return true;
}

}  // namespace

const std::vector<VillagerTrades::Trade>& VillagerTrades::tagTrades(const std::string& tag) {
    if (auto it = tags_.find(tag); it != tags_.end()) return it->second;
    std::vector<Trade> out;
    const nlohmann::json doc = readJson(dataFile(root_, std::filesystem::path("tags") / "villager_trade" / (tag + ".json")));
    if (doc.is_object() && doc.contains("values")) {
        for (const auto& v : doc["values"]) {
            const std::string name = v.is_string() ? v.get<std::string>() : v.value("id", std::string());
            if (name.rfind('#', 0) == 0) {  // a tag in the tag
                const auto inner = tagTrades(strip(name.substr(1)));
                out.insert(out.end(), inner.begin(), inner.end());
                continue;
            }
            nlohmann::json t = readJson(dataFile(root_, std::filesystem::path("villager_trade") / (strip(name) + ".json")));
            if (!t.is_object()) t = nlohmann::json::object();
            Trade trade;
            trade.offer.costA = stackOf(t.value("wants", nlohmann::json()));
            trade.offer.costB = stackOf(t.value("additional_wants", nlohmann::json()));
            trade.offer.result = stackOf(t.value("gives", nlohmann::json()));
            // VillagerTrade's defaults: 4 uses, 1 xp, no reputation discount; the modifiers are applied as each offer is made (fromSet).
            trade.offer.maxUses = t.contains("max_uses") && t["max_uses"].is_number() ? t["max_uses"].get<int>() : 4;
            trade.offer.xp = t.contains("xp") && t["xp"].is_number() ? t["xp"].get<int>() : 1;
            trade.offer.priceMultiplier = t.contains("reputation_discount") && t["reputation_discount"].is_number() ? t["reputation_discount"].get<float>() : 0.0f;
            trade.modifiers = t.value("given_item_modifier", nlohmann::json());
            trade.wants = t.value("wants", nlohmann::json());
            trade.doublePriceTag = t.value("double_trade_price_enchantments", std::string());
            if (const auto m = t.find("given_item_modifier"); m != t.end() && m->is_array()) {
                for (const auto& f : *m) {
                    if (f.is_object() && strip(f.value("type", std::string())) == "exploration_map") trade.explore = f;
                }
            }
            if (t.contains("merchant_predicate")) {
                const auto& p = t["merchant_predicate"];
                if (p.contains("predicate") && p["predicate"].contains("minecraft:predicates") && p["predicate"]["minecraft:predicates"].contains("minecraft:villager/variant")) {
                    for (const auto& variant : p["predicate"]["minecraft:predicates"]["minecraft:villager/variant"]) trade.variants.push_back(strip(variant.get<std::string>()));
                }
            }
            trade.raw = t;
            out.push_back(std::move(trade));  // (even one that cannot be made: drawn, it fails, as in the game)
        }
    }
    return tags_.emplace(tag, std::move(out)).first->second;
}

// AbstractVillager.addOffersFromTradeSet: from the set's random sequence (the world's, by the set's random_sequence; else `rng`, the
// villager's own), `amount` draws from the tag's trades, each taken out of the pool unless duplicates are allowed; a trade that cannot be
// made (another villager type's, a filtered modifier failing, no price) still takes its draw. VillagerTrade.getOffer draws, in order: the
// modifiers, the price's count, the second price's, max_uses, xp and reputation_discount.
std::vector<net::TradeOffer> VillagerTrades::fromSet(const std::string& setPath, const std::string& variant, std::mt19937& rng) {
    gPack = &pack_;
    struct Reset {
        ~Reset() { gPack = nullptr; }
    } reset;
    const nlohmann::json set = readJson(dataFile(root_, std::filesystem::path("trade_set") / (setPath + ".json")));
    if (!set.is_object()) return {};
    const std::string tag = set.value("trades", std::string());
    if (tag.rfind('#', 0) != 0) return {};
    worldgen::XoroshiroRandomSource own(static_cast<std::uint64_t>(rng()) << 32 | rng(), static_cast<std::uint64_t>(rng()) << 32 | rng());
    const std::string sequence = set.value("random_sequence", std::string());
    worldgen::RandomSource& random = sequences != nullptr && !sequence.empty() ? static_cast<worldgen::RandomSource&>(sequences->get(sequence)) : own;
    std::vector<const Trade*> pool;
    for (const Trade& t : tagTrades(strip(tag.substr(1)))) pool.push_back(&t);
    const bool duplicates = set.value("allow_duplicates", false);
    const int amount = sampleInt(set.value("amount", nlohmann::json(1)), random);
    std::vector<net::TradeOffer> out;
    while (static_cast<int>(out.size()) < amount && !pool.empty()) {
        const std::size_t roll = static_cast<std::size_t>(random.nextInt(static_cast<int>(pool.size())));
        const Trade& t = *pool[roll];
        if (!duplicates) pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(roll));
        const auto make = [&]() -> std::optional<net::TradeOffer> {
            if (!t.variants.empty() && std::find(t.variants.begin(), t.variants.end(), variant) == t.variants.end()) return std::nullopt;
            if (t.offer.result.isEmpty()) return std::nullopt;
            net::TradeOffer offer = t.offer;
            int added = 0;
            if (!t.explore.is_null() && (!exploreMap || !exploreMap(offer.result, t.explore))) return std::nullopt;  // (no structure: the filtered map_id fails; it draws nothing)
            if (!applyModifiers(root_, t.modifiers, offer.result, added, random)) return std::nullopt;  // (a filtered modifier that failed: discarded)
            if (!t.doublePriceTag.empty() && added > 0 && hasEnchantmentIn(root_, offer.result, t.doublePriceTag)) added *= 2;
            if (const auto c = t.wants.find("count"); c != t.wants.end()) offer.costA.count = sampleInt(*c, random);
            if (offer.costA.isEmpty()) return std::nullopt;
            offer.costA.count = std::clamp(offer.costA.count + added, 0, std::max(1, offer.costA.maxStackSize()));
            if (offer.costA.count < 1) return std::nullopt;
            if (const auto b = t.raw.find("additional_wants"); b != t.raw.end() && b->is_object()) {
                if (const auto c = b->find("count"); c != b->end()) offer.costB.count = std::clamp(sampleInt(*c, random), 0, std::max(1, offer.costB.maxStackSize()));
                if (offer.costB.isEmpty() || offer.costB.count < 1) return std::nullopt;
            }
            if (const auto v = t.raw.find("max_uses"); v != t.raw.end()) offer.maxUses = std::max(1, sampleInt(*v, random));
            if (const auto v = t.raw.find("xp"); v != t.raw.end()) offer.xp = std::max(0, sampleInt(*v, random));
            if (const auto v = t.raw.find("reputation_discount"); v != t.raw.end()) offer.priceMultiplier = std::max(0.0f, sampleFloat(*v, random));
            return offer;
        };
        if (auto offer = make()) out.push_back(std::move(*offer));
        else if (duplicates) pool.erase(pool.begin() + static_cast<std::ptrdiff_t>(roll));
    }
    return out;
}

int VillagerTrades::xpToLevelUp(int level) {
    static constexpr int kThresholds[] = {0, 10, 70, 150, 250};
    return level >= 1 && level <= 4 ? kThresholds[level] : 0;
}

std::string VillagerTrades::professionOfJobSite(const std::string& block) {
    static const std::pair<const char*, const char*> kSites[] = {
        {"composter", "farmer"},       {"barrel", "fisherman"},          {"smoker", "butcher"},          {"blast_furnace", "armorer"},
        {"cartography_table", "cartographer"}, {"brewing_stand", "cleric"}, {"fletching_table", "fletcher"}, {"lectern", "librarian"},
        {"cauldron", "leatherworker"}, {"stonecutter", "mason"},          {"loom", "shepherd"},           {"smithing_table", "toolsmith"},
        {"grindstone", "weaponsmith"},
    };
    for (const auto& [site, profession] : kSites) {
        if (block == site) return profession;
    }
    return {};
}

ItemStack merchantCostA(const net::TradeOffer& offer) {
    ItemStack cost = offer.costA;
    if (cost.isEmpty()) return cost;
    const int share = std::max(0, static_cast<int>(std::floor(static_cast<float>(cost.count * offer.demand) * offer.priceMultiplier)));
    cost.count = std::clamp(cost.count + share + offer.specialPriceDiff, 1, std::max(1, cost.maxStackSize()));
    return cost;
}

void villagerSpecialPrices(std::vector<net::TradeOffer>& offers, int reputation, int heroAmplifier) {
    for (net::TradeOffer& o : offers) {
        o.specialPriceDiff = -static_cast<int>(std::floor(static_cast<float>(reputation) * o.priceMultiplier));
        if (heroAmplifier >= 0) o.specialPriceDiff -= std::max(static_cast<int>(std::floor((0.3 + 0.0625 * heroAmplifier) * o.costA.count)), 1);
    }
}

void restockOffer(net::TradeOffer& o) {
    o.demand = o.demand + o.uses - (o.maxUses - o.uses);
    o.uses = 0;
    o.outOfStock = false;
}

bool merchantSatisfied(const net::TradeOffer& offer, const ItemStack& a, const ItemStack& b) {
    const auto pays = [](const ItemStack& cost, const ItemStack& have) {
        if (cost.isEmpty()) return have.isEmpty();
        return !have.isEmpty() && have.item == cost.item && have.count >= cost.count;
    };
    return pays(merchantCostA(offer), a) && pays(offer.costB, b);
}

int merchantOfferFor(const std::vector<net::TradeOffer>& offers, const ItemStack& a, const ItemStack& b, int selected) {
    for (const auto& [x, y] : {std::pair<const ItemStack*, const ItemStack*>{&a, &b}, {&b, &a}}) {
        if (selected >= 0 && selected < static_cast<int>(offers.size()) && merchantSatisfied(offers[static_cast<std::size_t>(selected)], *x, *y)) return selected;
        for (std::size_t i = 0; i < offers.size(); ++i) {
            if (merchantSatisfied(offers[i], *x, *y)) return static_cast<int>(i);
        }
    }
    return -1;
}

}  // namespace falcon
