#pragma once

// What was changed in a world of the game's own, written into the game's files when the world is left: its chunks (blocks and what they hold), its entities,
// the player, the clock and the rest. Everything Firecrest has no notion of stays in them as it was.

#include "falcon/assets/nbt.hpp"
#include "falcon/world/game_world.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

// <world>/falcon_exchange.dat: how level.dat was when Firecrest last read or wrote it (another one now: Minecraft played the world since, and its files count),
// and what the chunks held when they were last written, so only what changed since is written again.
struct ExchangeNote {
    struct Written {
        std::map<std::int64_t, std::int64_t> blocks, entities;  // chunk (exchangeKey) -> what was in it, as a number
    };
    bool there = false;
    int from = 0;  // the DataVersion the world had before Firecrest upgraded it; 0: it was this one's
    long long time = 0, lastPlayed = 0;  // level.dat's
    std::map<std::string, Written> dimensions;  // "minecraft:overworld" ...
};
[[nodiscard]] inline std::int64_t exchangeKey(ChunkPos p) { return static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::uint32_t>(p.x)) << 32 | static_cast<std::uint32_t>(p.z)); }
[[nodiscard]] inline ChunkPos exchangeChunk(std::int64_t key) { return {static_cast<int>(static_cast<std::uint64_t>(key) >> 32), static_cast<int>(static_cast<std::uint32_t>(key))}; }
[[nodiscard]] ExchangeNote readExchangeNote(const std::filesystem::path& worldDir);
[[nodiscard]] bool writeExchangeNote(const std::filesystem::path& worldDir, const ExchangeNote& note);
// Whether Minecraft has played the world since Firecrest last had it. `saveTime`: the game time of Firecrest's own save, for one from before there was a note.
[[nodiscard]] bool gamePlayedSince(const std::filesystem::path& worldDir, const ExchangeNote& note, long long saveTime);

// Whether Minecraft is running with this world on this computer (it holds a lock on session.lock, which Windows does not let others read).
[[nodiscard]] bool gameHasOpen(const std::filesystem::path& worldDir);

struct GameWorldWrite {
    struct Part {
        std::string id;  // "minecraft:overworld"
        int dimension = 0;
        std::shared_ptr<GameChunks> game;
        const WorldSave* save = nullptr;  // the dimension's own: its containers, mobs and items
        const WorldEdits* edits = nullptr;
        // The chunk as it is generated (with or without the edits): for one the game has not finished. It may come from what is loaded.
        std::function<std::shared_ptr<const Chunk>(int x, int z, worldgen::ChunkExtras&)> make;
    };
    std::filesystem::path world, dataRoot;  // (data/minecraft/advancement: what an advancement asks for)
    const LevelInfo* info = nullptr;
    const BlockRegistry* registry = nullptr;
    std::vector<Part> parts;  // the Overworld's first: the player, the maps and all that there is one of are in its save
    std::string account;      // the player's UUID when the world names none
    std::string playerIn;     // the dimension the player is in ("minecraft:the_nether")
    std::function<void(float)> progress;  // 0..1, now and then
};
struct GameWorldWritten {
    int chunks = 0, made = 0, blocks = 0, entityChunks = 0, entities = 0;
    std::string error;  // empty: all of it is in the game's files
};
[[nodiscard]] GameWorldWritten writeGameWorld(const GameWorldWrite& job);

// The block entity a block has in the game ("minecraft:sign"); empty: none.
[[nodiscard]] std::string gameBlockEntityId(std::string_view block);
// A storage of ours as the game's block entity, over what the game had there (null: nothing).
[[nodiscard]] NbtTag gameBlockEntity(const std::string& id, const std::array<int, 3>& pos, BlockStorage& storage, const NbtTag* had);

// Puts packed records into region files, each into free room and its place in the table last: a cut-off write leaves the old one.
class RegionWriter {
public:
    explicit RegionWriter(std::filesystem::path folder);  // <dimension>/region, /entities, /poi
    ~RegionWriter();
    // False: the card is full or cannot be written.
    [[nodiscard]] bool put(int chunkX, int chunkZ, const NbtTag& root);

private:
    [[nodiscard]] bool open(int rx, int rz);
    std::filesystem::path folder_;
    struct File;
    std::unique_ptr<File> file_;
};

}  // namespace falcon
