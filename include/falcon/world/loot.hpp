#pragma once

#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_stack.hpp"

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <filesystem>
#include <functional>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon {

class RandomSequences;

// What a broken block gives: the game's own block loot tables (data/<namespace>/loot_table/blocks/<block>.json), worked out for a player with the tool in their hand.
// The parts that need things Falcon does not have are answered the way a bare game would: no enchantment is ever present (so silk touch never applies and fortune
// is level 0). Conditions and functions it does not know are taken as met and as not changing anything. Whether the tool is the right one to get drops from the block at all is a separate question (see MiningRules::correctForDrops).
// Main thread only: the tables are read when first needed and kept.
class BlockLoot {
public:
    // `dataRoot` is the folder that holds data/<namespace>/... (ResourceManager::dataRoot()).
    BlockLoot(std::filesystem::path dataRoot, const BlockRegistry& registry);
    ~BlockLoot();

    // `at`: where the block is, for location_check (null: such a condition counts as met); `blast`: the radius of the explosion that breaks it
    // when its drops are to be thinned (survives_explosion, explosion_decay), else 0.
    [[nodiscard]] std::vector<ItemStack> drops(Block block, const ItemStack& tool, std::mt19937& random, const std::array<int, 3>* at = nullptr, float blast = 0.0f) const;
    // What a container's loot table ("chests/spawn_bonus_chest") puts in it, laid out the way LootTable.fill does: the stacks rolled, some split
    // in two while there are free slots, shuffled, each in a random slot. The result has `slots` entries (empty where nothing went).
    [[nodiscard]] std::vector<ItemStack> containerLoot(const std::string& table, int slots, std::mt19937& random, const std::array<int, 3>* at = nullptr) const;
    // A table rolled once as it stands ("gameplay/fishing"); `openWater` answers a fishing hook's in_open_water.
    // `luck`: the roller's luck (a rod's luck of the sea level), which moves each entry's weight by its quality.
    [[nodiscard]] std::vector<ItemStack> rollTable(const std::string& table, std::mt19937& random, bool openWater, int luck = 0, const std::array<int, 3>* at = nullptr) const;
    // The world a location_check looks at: the block at a place, and its biome's name ("minecraft:jungle"). Unset: the condition counts as met.
    std::function<Block(int, int, int)> blockAt;
    std::function<std::string(int, int, int)> biomeAt;
    // The exploration_map function (ExplorationMapFunction): turns the stack into a map of the nearest structure the function names; false
    // when there is none (the stack is then discarded, as the tables' "filtered" map_id check does). Unset: every such stack is discarded.
    std::function<bool(ItemStack&, const nlohmann::json&)> exploreMap;

    // Who died and how, for an entity's loot table (the THIS_ENTITY, ATTACKING_PLAYER and DAMAGE_SOURCE parameters).
    struct EntityKill {
        bool onFire = false, baby = false, byPlayer = false, captain = false, sheared = false;
        int size = 0;              // a slime's or magma cube's
        std::string vehicle;       // the type it rides
        std::string sheepColor;    // "white" ...
        std::string attacker;      // the killer's type ("player", "skeleton", "frog" ...), empty: none
        std::string frogVariant;   // a frog killer's variant ("temperate" ...)
        int looting = 0;           // the killer's weapon's looting
        bool smelts = false;       // the killer's weapon smelts loot (#smelts_loot: fire aspect)
    };
    // An item modifier (one, or a list) worked on a stack by itself (/item modify).
    void modify(const nlohmann::json& modifier, ItemStack& stack, std::mt19937& random, const std::array<int, 3>* at) const;
    [[nodiscard]] bool hasTable(const std::string& path) const { return table(path) != nullptr; }
    // An entity's table ("entities/zombie") rolled for that death. A table that names a random_sequence draws from the world's stream for it
    // (`sequences`; LootTable.getRandomItems), else from `random`.
    [[nodiscard]] std::vector<ItemStack> entityDrops(const std::string& table, const EntityKill& kill, std::mt19937& random, RandomSequences* sequences) const;

private:
    struct Context;
    [[nodiscard]] const nlohmann::json* table(const std::string& path) const;  // "blocks/stone", "chests/spawn_bonus_chest"
    [[nodiscard]] std::vector<ItemStack> roll(const nlohmann::json& doc, Context& c) const;
    [[nodiscard]] const nlohmann::json* predicate(const std::string& id) const;
    [[nodiscard]] const nlohmann::json* instrumentTag(const std::string& name) const;  // the values of a tag of instruments
    [[nodiscard]] bool met(const nlohmann::json& condition, Context& c, int depth = 0) const;
    [[nodiscard]] bool allMet(const nlohmann::json& holder, const char* key, Context& c) const;
    [[nodiscard]] bool locationMatches(const nlohmann::json& condition, const Context& c) const;
    void runEntry(const nlohmann::json& entry, Context& c, std::vector<ItemStack>& out, bool conditionsChecked = false) const;
    void applyModifiers(const nlohmann::json& modifiers, Context& c, ItemStack& stack) const;
    [[nodiscard]] int sampleCount(const nlohmann::json& provider, Context& c) const;

    std::filesystem::path root_;

public:
    std::filesystem::path pack;  // a data pack whose tables take the place of the game's (an experiment); empty: none

private:
    const BlockRegistry& registry_;
    mutable std::unordered_map<std::string, std::shared_ptr<nlohmann::json>> tables_;
    mutable std::unordered_map<std::string, std::shared_ptr<nlohmann::json>> predicates_;
};

}  // namespace falcon
