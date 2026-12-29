#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace falcon {

// Every block of the world that is not what the generator makes: the player's changes, and where water has flowed. The terrain itself is not stored, only
// this difference: a world is its seed plus its edits, and a chunk that is made again (after it was out of range for long, or after the game was
// closed) gets its edits put back at once, from any thread.
class WorldEdits {
public:
    WorldEdits() = default;
    WorldEdits(const WorldEdits& other) : WorldEdits(other, std::lock_guard<std::mutex>(other.mutex_)) {}  // (for a save written on another thread)
    void set(int x, int y, int z, Block block);
    // Puts the edits of the chunk into it (the chunk is not shared with anyone yet, or its owner is the caller).
    void applyTo(ChunkPos pos, Chunk& chunk) const;
    // The registry's biomes in its order: a save names what its numbers mean, as another version of the game shifts them. To set before fromNbt().
    void nameBiomes(std::vector<std::string> names) { biomeNames_ = std::move(names); }
    // The biomes changed (/fillbiome), by 4 x 4 x 4 cell: qx = x >> 2 and so on.
    void setBiome(int qx, int qy, int qz, std::uint8_t biome);
    [[nodiscard]] int biome(int qx, int qy, int qz) const;  // -1: as it was generated
    void applyBiomes(ChunkPos pos, Chunk& chunk) const;     // (applyTo does it too)
    // Every edit within `reach` blocks (across) of (x, z).
    void forEachNear(int x, int z, int reach, const std::function<void(int x, int y, int z, Block b)>& visit) const;
    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t chunkCount() const;
    // Every changed block of one chunk; the chunks with any (or with biomes of their own); whether its biomes are changed.
    void forEachIn(ChunkPos pos, const std::function<void(int x, int y, int z, Block b)>& visit) const;
    [[nodiscard]] std::vector<ChunkPos> chunksChanged() const;
    [[nodiscard]] bool biomesChanged(ChunkPos pos) const;
    // Changed since the last toNbt() or fromNbt().
    [[nodiscard]] bool changed() const;
    void clear();

    // The edits as one compound: a palette of block names ("oak_log[axis=y]") and, per chunk, an int array of (position, palette index) pairs.
    [[nodiscard]] NbtTag toNbt(const BlockRegistry& registry);
    // Replaces the edits with what `tag` holds; false if it is not what toNbt() writes (a block name this game does not know is skipped).
    bool fromNbt(const NbtTag& tag, const BlockRegistry& registry);

private:
    WorldEdits(const WorldEdits& other, const std::lock_guard<std::mutex>&)
        : chunks_(other.chunks_), biomes_(other.biomes_), biomeNames_(other.biomeNames_), changed_(other.changed_) {}
    mutable std::mutex mutex_;
    // chunk -> (local position: x | z << 4 | (y - kMinY) << 8) -> the block's state
    std::unordered_map<ChunkPos, std::unordered_map<std::uint32_t, std::uint16_t>, ChunkPosHash> chunks_;
    std::unordered_map<ChunkPos, std::map<std::uint16_t, std::uint8_t>, ChunkPosHash> biomes_;  // chunk -> (BiomeGrid's index -> biome)
    std::vector<std::string> biomeNames_;
    bool changed_ = false;
};

// What of the player is kept.
struct SavedPlayer {
    double x = 0.0, y = 0.0, z = 0.0;
    float yaw = 0.0f, pitch = 0.0f;
    bool flying = false;
    float health = 20.0f;
    int food = 20;
    float saturation = 5.0f;
    int level = 0;
    float progress = 0.0f;
    int selectedSlot = 0;
    int gameType = -1;  // -1: not stored
    std::vector<std::string> tags;  // the player's command tags (/tag)
    std::vector<std::string> recipes;  // the recipes the player has unlocked (ids: "oak_planks")
    int recipeBook = 0;  // the recipe books open (bit 0-3) and showing only what can be made (bit 4-7), by RecipeBookType
    std::vector<std::pair<int, ItemStack>> inventory;  // (slot, stack) of the non-empty slots
};

// One world's own save, <world folder>/falcon_save.dat: the player and the items lying about (as gzip NBT), and the block edits.
struct WorldSave {
    static constexpr int kVersion = 1;
    bool hasPlayer = false;
    SavedPlayer player;
    std::vector<ItemEntity> items;
    std::map<std::string, std::string> gameRules;  // the game rules that differ from their defaults (/gamerule)
    int difficulty = -1;                           // -1: not stored
    std::map<std::string, std::int64_t> stats;     // the statistics ("custom/jump", "mined/stone", ...)
    std::vector<std::string> advancements;         // the advancements that are done ("story/mine_stone")
    NbtTag mobs;                                   // the mobs and the chunks that had their animals (Mobs::toNbt); type End: none stored
    bool seenCredits = false;                      // the end poem has been shown
    int dragonState = 0;                           // 0 the Ender Dragon has not been met, 1 it is in the End, 2 it was killed
    int dragonPillars = 0;                         // pillars still to be built again by a dragon's return (a bit each)
    int dragonGateways = 0;                        // the fight's gateways placed: how many deaths each took one from the seed's shuffled ring
    std::vector<std::array<int, 6>> gatewayExits;  // the End gateways found or made in play: where each stands, and where it leads
    int dimension = 0;                             // the dimension the player is in: 0 Overworld, 1 Nether, 2 End
    long long dayTime = -1;                        // the time of day in ticks (world/day_cycle.hpp); -1: not stored (a world from before there was a clock)
    long long gameTime = 0;                        // the ticks the world has run
    NbtTag paintings;                              // the paintings (GameSession::paintingsToNbt); type End: none stored
    NbtTag frames;                                 // the item frames (GameSession::framesToNbt); type End: none stored
    NbtTag maps;                                   // the maps ({next, maps: [MapData + id]}); type End: none stored
    NbtTag containers;                             // what the chests, furnaces ... hold (BlockStorages::toNbt); type End: none stored
    std::vector<std::pair<int, ItemStack>> enderChest;  // (slot, stack) of the player's ender chest
    NbtTag weather;                                // the Overworld's weather (Weather::toNbt); type End: none stored
    NbtTag border;
    NbtTag storage;                                // the command storage (/data ... storage): id -> its compound
    NbtTag raid;                                   // the raid going on (GameSession::raidToNbt); type End: none
    NbtTag taken;                                  // a world of the game's own: the chunks whose block entities are ours by now (GameChunks::takenToNbt)
    NbtTag takenMobs;  // the same for the entities (0.35.0; type End: none)
    NbtTag inhabited;                              // GameSession::inhabited_: dimension, x, z, ticks for each square; type End: none
    NbtTag effects;                                // the player's status effects (StatusEffects::toNbt); type End: none stored                                 // the world border (WorldBorder::toNbt); type End: none stored
};

// An item stack as NBT ({id, count, damage, name, components}) and back (an item this game does not know gives an empty stack).
[[nodiscard]] NbtTag stackToNbt(const ItemStack& stack);
[[nodiscard]] ItemStack stackFromNbt(const NbtTag& tag);

// Writes the save: the file is written whole beside the old one and then swapped in, the previous copy is kept as falcon_save.dat_old. Returns "" or
// what went wrong.
[[nodiscard]] std::string writeWorldSave(const std::filesystem::path& file, const WorldSave& save, WorldEdits& edits, const BlockRegistry& registry);
// Reads it (falling back to the _old copy if the file is damaged). False, with `error` empty, when there is no save yet; false with a message when it
// is unreadable.
[[nodiscard]] bool readWorldSave(const std::filesystem::path& file, WorldSave& save, WorldEdits& edits, const BlockRegistry& registry, std::string& error);

}  // namespace falcon
