#pragma once

// A world folder of the game itself (26.4.1), played as it is: its finished chunks come from its region files, the rest is generated, and Firecrest's own
// changes lie on top (falcon_save.dat beside the game's files) until the world is left: then they go into the game's files (world/game_export.hpp).

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/level_info.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace falcon {

class BlockSupport;

// The chunks of one dimension's folder (<world>/dimensions/minecraft/overworld). Thread-safe: the chunk workers read through it.
class GameChunks {
public:
    // `biomes`: the generator's, in its order (worldgen::biomeNamesOf); none: the chunks get no biomes.
    GameChunks(std::filesystem::path dimensionDir, const BlockRegistry& registry, const std::vector<std::string>& biomes);
    ~GameChunks();

    // The chunk with its biomes, when the game has finished it; null when it has not, or its record cannot be read (logged once): it is to be generated.
    // `blockEntities`: what its blocks hold, each with the block's name as its "id"; none for a chunk that was taken over already.
    // One of an older version comes as this one has it (world/old_worlds.hpp); it ended at 0 before 1.18, and `below` makes what is under that.
    using Below = std::function<std::shared_ptr<const Chunk>()>;
    [[nodiscard]] std::shared_ptr<Chunk> read(int chunkX, int chunkZ, std::vector<NbtTag>& blockEntities, const Below& below = {});
    // What tells how a fence, a pane or stairs of before 1.13 join (it was not saved then); without it they stand alone.
    void setSupport(std::shared_ptr<const BlockSupport> support) { support_ = std::move(support); }
    // The blocks of the nether portals the game knows within `reach` (across) of (x, z), from its points of interest: their chunks need not be in.
    [[nodiscard]] std::vector<std::array<int, 3>> portalsNear(int x, int z, int reach);

    // The chunks whose block entities are Firecrest's by now: what the game's file says of them no longer counts (a chest emptied here stays empty).
    void take(ChunkPos pos);
    void giveBack(ChunkPos pos);  // (read again the next time)
    [[nodiscard]] bool taken(ChunkPos pos) const;
    [[nodiscard]] NbtTag takenToNbt(const std::unordered_set<ChunkPos, ChunkPosHash>& without = {}) const;  // (x, z) pairs; type End: none
    void takenFromNbt(const NbtTag& tag);
    // The entities the game keeps for the chunk, finished or not; an empty list once they are taken over (the same as above, told apart from the blocks as
    // 0.34.0's saves know only those).
    [[nodiscard]] NbtTag entities(int chunkX, int chunkZ);
    // Those that stand in the chunk's own record (before 1.17), as today's; and whether there are any.
    [[nodiscard]] NbtTag entitiesAsSaved(int chunkX, int chunkZ);
    [[nodiscard]] bool entitiesWithin(ChunkPos pos) { return !entitiesAsSaved(pos.x, pos.z).items.empty(); }
    void takeEntities(ChunkPos pos);
    [[nodiscard]] bool entitiesTaken(ChunkPos pos) const;
    [[nodiscard]] NbtTag entitiesTakenToNbt() const;
    void entitiesTakenFromNbt(const NbtTag& tag);

    // For whoever writes the files (world/game_export.cpp): the record as it is packed (empty: none), the names behind a chunk's biome numbers, and
    // the open files let go, as they are about to change.
    [[nodiscard]] std::vector<unsigned char> packed(const char* kind, int chunkX, int chunkZ) { return record(kind, chunkX, chunkZ); }
    [[nodiscard]] const std::vector<std::string>& biomeNames() const { return biomeNames_; }
    [[nodiscard]] const std::filesystem::path& folder() const { return dir_; }
    void closeFiles();

private:
    struct Region {
        std::string name;
        std::ifstream file;
        std::array<std::uint32_t, 1024> places{};  // sector << 8 | sectors, 0: no such chunk
    };
    [[nodiscard]] std::vector<unsigned char> record(const char* kind, int chunkX, int chunkZ);  // as it is packed; empty: none
    [[nodiscard]] Block blockOf(const NbtTag& entry, bool old);
    // A chunk of before 1.18 ("Level"), its blocks alone; null: none, or one the game has not finished.
    struct OldChunk {
        std::shared_ptr<Chunk> blocks;
        NbtTag level;
        int version = 0;
        bool numbered = false;  // (before 1.13)
    };
    [[nodiscard]] OldChunk oldBlocks(int chunkX, int chunkZ, const NbtTag& root);
    [[nodiscard]] std::shared_ptr<Chunk> readOld(int chunkX, int chunkZ, const NbtTag& root, std::vector<NbtTag>& blockEntities, bool wanted, const Below& below);
    [[nodiscard]] std::shared_ptr<const Chunk> oldNeighbour(int chunkX, int chunkZ);
    [[nodiscard]] std::optional<NbtTag> oldRoot(int chunkX, int chunkZ, bool blocks);
    void joinOld(int chunkX, int chunkZ, Chunk& chunk);
    void complain(const std::string& what);  // (each once)

    std::filesystem::path dir_;
    const BlockRegistry& registry_;
    std::unordered_map<std::string, std::uint8_t> biomes_;
    std::vector<std::string> biomeNames_;
    std::uint8_t plains_ = 0;
    mutable std::mutex filesMutex_, stateMutex_;
    std::list<Region> regions_;  // the last ones read from, the newest first
    std::unordered_map<std::string, Block> blocks_;
    std::unordered_set<std::string> said_;
    std::unordered_set<ChunkPos, ChunkPosHash> taken_, entitiesTaken_;
    std::map<std::pair<int, int>, std::vector<std::array<int, 3>>> portals_;  // (by chunk, once looked for)
    std::shared_ptr<const BlockSupport> support_;
    std::vector<std::optional<Block>> numbers_;  // id << 4 | data, once met
    std::list<std::pair<ChunkPos, std::shared_ptr<const Chunk>>> neighbours_;  // the last few looked at for joinOld
    long read_ = 0;
    double readMs_ = 0.0;
};

// The game's item ({id, count, components}) as ours; empty for one we do not know.
[[nodiscard]] ItemStack stackFromGame(const NbtTag& item);
// The game's inventory list ([{Slot, id, ...}]).
[[nodiscard]] std::vector<std::pair<int, ItemStack>> slotsFromGame(const NbtTag* list);

// A block entity of GameChunks::read into `to`. What is made later goes into `rest`, as the generator's own does: a chest nobody has opened yet, a trial
// spawner, a gateway's exit. False: nothing we keep.
bool takeOverBlockEntity(const NbtTag& entity, BlockStorages& to, worldgen::ChunkExtras& rest);

// The storage the block's data belongs in (None: none of ours, but it may have some in the game: gameBlockEntityId).
[[nodiscard]] StorageKind kindInWorld(std::string_view block);

// What level.dat ("Data") and world_gen_settings.dat ("data") say of the game's own world: LevelInfo::fromGame, or why not in LevelInfo::unreadable.
void describeGameWorld(const std::filesystem::path& worldDir, const NbtTag& data, const NbtTag* generation, LevelInfo& info);

// How the game left the world: the player, the time, the weather, the border and the rules, as a save of ours that has no edits yet.
struct GameSave {
    WorldSave save;
    std::string dimension;  // the player's ("minecraft:the_nether")
    NbtTag along = NbtTag::ofList({});  // the entities that came with the player: what they ride, a parrot on their shoulder (the game's form)
};
// A map's file ("data"), as MapData::fromNbt takes it; and the number the next new map gets.
[[nodiscard]] std::optional<NbtTag> readGameMap(const std::filesystem::path& worldDir, int id);
[[nodiscard]] int nextGameMap(const std::filesystem::path& worldDir);
// Whose player it is: level.dat's, else the account's, else the only one there is; empty: there is none yet.
[[nodiscard]] std::string gamePlayer(const std::filesystem::path& worldDir, const LevelInfo& info, const std::string& account);
// `account`: the player when level.dat does not name one (a server's world).
[[nodiscard]] GameSave readGameSave(const std::filesystem::path& worldDir, const LevelInfo& info, const std::string& account);

}  // namespace falcon
