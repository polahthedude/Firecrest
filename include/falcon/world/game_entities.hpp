#pragma once

// The game's own entities (a world folder's entities/ files) as Firecrest's, and back. What Firecrest keeps nothing of travels along in the mob's "origin", so
// a world that goes back and forth loses nothing: an owner's name, a brain's memories, an armor stand's pose. Kinds Firecrest does not have (a display, an
// arrow in a wall) are not taken: they stay in the file as they are.

#include "falcon/assets/nbt.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <functional>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace falcon {

struct GameEntityContext {
    long long gameTime = 0;
    std::array<std::int32_t, 4> player{};  // the player's UUID: whose pets, whose gossip; all 0: not known
};

// The entities of one chunk.
struct GameEntities {
    NbtTag mobs = NbtTag::ofList({});       // as Mobs::loadList takes them
    std::vector<ItemEntity> items;
    NbtTag orbs = NbtTag::ofList({});       // as ExperienceOrbs::fromNbt takes them
    NbtTag frames = NbtTag::ofList({});     // as GameSession::framesFromNbt does
    NbtTag paintings = NbtTag::ofList({});  // the same; width and height are the session's to look up
    std::vector<worldgen::ChunkExtras::Loot> loot;  // minecarts whose chest nobody has opened
    [[nodiscard]] bool empty() const { return mobs.items.empty() && items.empty() && orbs.items.empty() && frames.items.empty() && paintings.items.empty() && loot.empty(); }
};

// Whether Firecrest takes this entity (with everything that rides it) over, and so writes it itself from then on.
[[nodiscard]] bool takesEntity(const NbtTag& entity);
void takeOverEntities(const NbtTag& list, const GameEntityContext& context, GameEntities& out);
void takeOverBees(const NbtTag& hive, const GameEntityContext& context, GameEntities& out);  // the bees at home in a beehive block entity

// Back: (the chunk it stands in, the entity as the game saves it) of each. `mobs`: Mobs::listToNbt's; riders go inside what they ride. `onlyKept`: whether a chunk
// takes no more than the mobs that would not despawn or be made again (tamed, named, leashed ...): one the game is still to make, animals and all.
using PlacedEntity = std::pair<ChunkPos, NbtTag>;
void mobsToGame(const NbtTag& mobs, const GameEntityContext& context, const std::function<bool(ChunkPos)>& onlyKept, std::vector<PlacedEntity>& out);
void itemsToGame(const std::vector<ItemEntity>& items, const GameEntityContext& context, std::vector<PlacedEntity>& out);
void orbsToGame(const NbtTag& orbs, std::vector<PlacedEntity>& out);
void framesToGame(const NbtTag& frames, int dimension, std::vector<PlacedEntity>& out);
void paintingsToGame(const NbtTag& paintings, int dimension, std::vector<PlacedEntity>& out);

// Our item as the game's ({id, count, components}).
[[nodiscard]] NbtTag gameItem(const ItemStack& stack);
// The words of a text component, without its colours.
[[nodiscard]] std::string wordsOf(const NbtTag& text);
// "1e286f74-5685-31d9-b011-f92f05bdb1aa" as the game's four ints; zeros for anything else.
[[nodiscard]] std::array<std::int32_t, 4> uuidInts(const std::string& text);

}  // namespace falcon
