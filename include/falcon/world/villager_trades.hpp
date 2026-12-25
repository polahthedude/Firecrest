#pragma once

#include "falcon/net/protocol_data.hpp"
#include "falcon/world/random_sequences.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace falcon {

// A villager's trades from the game's data: trade_set/<profession>/level_N.json names a tag of villager_trade files and how many of them
// a villager takes when it reaches that level.
class VillagerTrades {
public:
    // `pack`: a data pack whose trades and tags take the place of the game's (the Trade Rebalance experiment); empty: none.
    explicit VillagerTrades(std::filesystem::path dataRoot, std::filesystem::path pack = {}) : root_(std::move(dataRoot)), pack_(std::move(pack)) {}

    // The offers a villager of this profession ("farmer") and variant ("plains") gains at `level` (1..5): `amount` different ones of the set.
    [[nodiscard]] std::vector<net::TradeOffer> offers(const std::string& profession, int level, const std::string& variant, std::mt19937& rng) {
        return fromSet(profession + "/level_" + std::to_string(level), variant, rng);
    }
    // Any trade set by its path under trade_set ("wandering_trader/buying").
    [[nodiscard]] std::vector<net::TradeOffer> fromSet(const std::string& set, const std::string& variant, std::mt19937& rng);

    // VillagerData.NEXT_LEVEL_XP_THRESHOLDS: the experience a villager of `level` needs to reach the next (0 at 5: the top).
    [[nodiscard]] static int xpToLevelUp(int level);
    // The profession a job site block gives ("composter" -> "farmer"); empty for any other block.
    [[nodiscard]] static std::string professionOfJobSite(const std::string& block);
    // given_item_modifier's exploration_map (explorer maps): makes the result a map of the nearest structure; false (no offer) when none.
    std::function<bool(ItemStack&, const nlohmann::json&)> exploreMap;
    // The world's random sequences, which the trade sets draw from (null: each villager's own random).
    RandomSequences* sequences = nullptr;

private:
    struct Trade {
        net::TradeOffer offer;
        std::vector<std::string> variants;  // merchant_predicate: only villagers of these variants (empty: any)
        nlohmann::json explore;             // its exploration_map modifier (null: none)
        nlohmann::json modifiers;           // given_item_modifier (enchantments, dyes, potions, stews), applied when the offer is made
        nlohmann::json wants;               // its cost as written (a count may be a number provider)
        std::string doublePriceTag;         // double_trade_price_enchantments: an enchantment in this tag doubles the added price
        nlohmann::json raw;                 // the whole villager_trade file (its number providers are drawn as the offer is made)
    };
    const std::vector<Trade>& tagTrades(const std::string& tag);
    std::filesystem::path root_, pack_;
    std::map<std::string, std::vector<Trade>> tags_;
};

// MerchantOffers.getRecipeFor with MerchantContainer.updateSellItem: the offer the two payment slots pay for (the chosen one first, then
// the first that they satisfy, in either order). -1 for none.
[[nodiscard]] int merchantOfferFor(const std::vector<net::TradeOffer>& offers, const ItemStack& a, const ItemStack& b, int selected);
// MerchantOffer.getCostA: the base count, plus its share by the demand, plus the special price (this player's), from 1 to a stack.
[[nodiscard]] ItemStack merchantCostA(const net::TradeOffer& offer);
// Villager.updateSpecialPrices: each offer cheaper by the reputation times its price multiplier, and with the hero of the village
// effect (`heroAmplifier`, -1: none) by 30 % (6.25 % more a level) of its base count, at least 1.
void villagerSpecialPrices(std::vector<net::TradeOffer>& offers, int reputation, int heroAmplifier);
// MerchantOffer.updateDemand and resetUses at a restock.
void restockOffer(net::TradeOffer& offer);
// MerchantOffer.satisfiedBy: `a` pays for costA (its price now) and `b` for costB (an empty costB wants an empty slot).
[[nodiscard]] bool merchantSatisfied(const net::TradeOffer& offer, const ItemStack& a, const ItemStack& b);

}  // namespace falcon
