#pragma once

// Enchantments (data/minecraft/enchantment, EnchantmentHelper, EnchantmentMenu's choices): what a stack is enchanted with (its
// "enchantments" or, for a book, "stored_enchantments" component, kept as text), the game's enchantment definitions, and the enchanting
// table's costs and picks with the game's random numbers. The effects themselves are applied where they happen (mining, combat, loot ...)
// by asking levelOf().

#include "falcon/world/item_stack.hpp"
#include "falcon/worldgen/random.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace falcon {

class ItemTags;

// The level of `id` ("sharpness", no namespace) on a stack: its enchantments component (or stored_enchantments with `stored`); 0 when none.
[[nodiscard]] int enchantmentLevel(const ItemStack& stack, std::string_view id, bool stored = false);
// Every enchantment on a stack, in the order written.
[[nodiscard]] std::vector<std::pair<std::string, int>> enchantmentList(const ItemStack& stack, bool stored = false);
// Puts these enchantments on (ItemStack.enchant; a book's go into stored_enchantments), keeping the stack's other components.
void setEnchantments(ItemStack& stack, const std::vector<std::pair<std::string, int>>& list, bool stored = false);
[[nodiscard]] inline bool isEnchanted(const ItemStack& s) { return !enchantmentList(s).empty(); }
// ItemStack.hasFoil: the stack's enchantment_glint_override, else the item's own (enchanted books ...), else enchanted, or a potion with an effect (as before 1.19.4).
[[nodiscard]] bool hasFoil(const ItemStack& s);
// The armour trim of a stack as "pattern/material" ("coast/gold"); "" for none.
[[nodiscard]] std::string armorTrim(const ItemStack& s);

// trim_material/<id>.json and trim_pattern/<id>.json, the game's and the data packs'. Ids without "minecraft:".
struct TrimPart {
    std::string translate;               // its name's translation key
    std::uint32_t color = 0xFFAAAAAAu;   // a material's text colour
    std::string asset;                   // a material's palette ("ns:trim/quartz"), a pattern's picture ("ns:coast")
};
void loadTrims(const std::filesystem::path& dataDir);
[[nodiscard]] std::optional<TrimPart> trimMaterial(const std::string& id);
[[nodiscard]] std::optional<TrimPart> trimPattern(const std::string& id);
// TextureTransform.setupGlintTexturing(scale) at `millis` (Util.getMillis) and glintSpeed: a model uv to a uv of the repeating glint picture
// (scale 8 for GUI items over the items atlas, 0.5 for items in the world, 0.16 for worn armour over its layer's picture).
[[nodiscard]] std::array<float, 2> glintUv(float u, float v, float scale, double millis, float speed);
// Soul Speed's movement efficiency on a soul block at `level` (0.35 a level, 1 at most) and Swift Sneak's sneaking speed (0.3, plus 0.15 a level).
[[nodiscard]] double soulSpeedEfficiency(int level);
[[nodiscard]] double sneakingSpeedFor(int level);
// The (x, z) block columns Frost Walker freezes around a player at (x, z) on the ground: those whose centre is within 2 + level of it.
[[nodiscard]] std::vector<std::array<int, 2>> frostWalkerCells(double x, double z, int level);

struct EnchantmentDef {
    std::string id;  // "sharpness"
    int weight = 1, maxLevel = 1, anvilCost = 1;
    int minBase = 1, minPer = 0, maxBase = 1, maxPer = 0;  // Enchantment.Cost: base + per level above the first
    std::vector<std::uint16_t> supported, primary;  // item ids (sorted); primary empty: the supported ones
    std::vector<std::string> exclusive;             // the enchantments it does not go with (its exclusive_set)
    [[nodiscard]] int minCost(int level) const { return minBase + minPer * (level - 1); }
    [[nodiscard]] int maxCost(int level) const { return maxBase + maxPer * (level - 1); }
    [[nodiscard]] bool supports(Item item) const;
    [[nodiscard]] bool isPrimary(Item item) const;
};

class Enchantments {
public:
    // Reads data/minecraft/enchantment/*.json and the enchantment and item tags. Null and `error` when there are none.
    [[nodiscard]] static std::shared_ptr<const Enchantments> load(const std::filesystem::path& gameDataDir, std::string& error);
    // A set made by hand (tests): `table` in the order the enchanting table considers them.
    [[nodiscard]] static std::shared_ptr<const Enchantments> make(std::vector<EnchantmentDef> defs, std::vector<std::string> table);

    [[nodiscard]] const EnchantmentDef* find(std::string_view id) const;
    [[nodiscard]] const std::vector<std::string>& tableOrder() const { return table_; }  // #in_enchanting_table, in its order
    [[nodiscard]] static bool compatible(const EnchantmentDef& a, const EnchantmentDef& b);

    using Pick = std::pair<const EnchantmentDef*, int>;
    // EnchantmentHelper.getEnchantmentCost: the cost of button `slot` (0-2) with this many bookshelves round the table.
    [[nodiscard]] static int tableCost(worldgen::RandomSource& random, int slot, int bookshelves, const ItemStack& stack);
    // EnchantmentHelper.selectEnchantment over the table's enchantments, for `level` (the cost).
    [[nodiscard]] std::vector<Pick> select(worldgen::RandomSource& random, const ItemStack& stack, int level) const;
    // A data pack's enchantment_provider/mob_spawn_equipment.json for one piece of a mob's gear (`special`: the local difficulty's
    // multiplier); nullopt when no pack has one (the game's own stands: Mobs::enchantSpawnGear).
    [[nodiscard]] std::optional<std::vector<Pick>> spawnGear(worldgen::RandomSource& random, const ItemStack& stack, float special) const;
    // EnchantmentMenu.getEnchantmentList: the random seeded with seed + slot; a book loses one of several at random. `clue` (when given and
    // the list is not empty): the one slotsChanged shows, drawn next from the same random.
    [[nodiscard]] std::vector<Pick> tableList(std::int32_t seed, const ItemStack& stack, int slot, int cost, int* clue = nullptr) const;

private:
    [[nodiscard]] std::vector<Pick> select(worldgen::RandomSource& random, const ItemStack& stack, int level, const std::vector<std::string>& pool) const;
    struct Provider {
        std::string type;               // "single", "by_cost" or "by_cost_with_difficulty"
        std::vector<std::string> pool;  // the enchantments it picks from (single: the one)
        int level = 1;                  // single
        int minCost = 1, maxCost = 1;   // by_cost: the range; by_cost_with_difficulty: the least and the span
    };
    std::optional<Provider> spawnGear_;
    std::vector<EnchantmentDef> defs_;
    std::vector<std::string> table_;
};

// GrindstoneMenu's result slot: what the enchantments ground off a stack are worth (each one's least cost; curses stay on and pay nothing).
// The block gives half the two inputs' sum, rounded up, plus a random part of the same.
[[nodiscard]] int grindstoneWorth(const Enchantments& all, const ItemStack& stack);

void installEnchantments(std::shared_ptr<const Enchantments> e);
[[nodiscard]] std::shared_ptr<const Enchantments> currentEnchantments();

}  // namespace falcon
