#pragma once

#include "falcon/world/block_registry.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <map>
#include <vector>

namespace falcon {

// What keeps a plant in the world, from the game's own rules (VegetationBlock.canSurvive, DoublePlantBlock.updateShape, DoorBlock):
//   * flowers, grass, ferns, saplings, sweet berry bushes need a block of the tag `supports_vegetation` below them (dirt, grass,
//     podzol, farmland, ...); crops `supports_crops` (farmland); dead bushes and the like `supports_dry_vegetation` (sand, terracotta,
//     dirt);
//   * a block with a `half` of lower/upper (tall grass, large ferns, sunflowers, lilacs, roses, peonies, tall seagrass, doors) is
//     two blocks: when one half is gone the other half goes too.
// The block classes come from the game's `block-behaviours.json`, the tags from `data/<namespace>/tags/block`. A block this does not
// know is left alone.
// Whether a generated two-block plant's top may go where `above` is: into air, and tall seagrass (a water plant) into water.
[[nodiscard]] bool upperHalfFits(const BlockRegistry& registry, Block lower, Block above);

class BlockSupport {
public:
    // Null (and `error`) if the game's files are not there.
    [[nodiscard]] static std::shared_ptr<const BlockSupport> loadFromGameData(const std::filesystem::path& gameDataDir, const BlockRegistry& registry,
                                                                              std::string& error);

    // `block` is a state that is about to be, or is, at (x, y, z); `at(x, y, z)` reads the world. True if it may stay there.
    // (The world generator asks this one: plants, torches and two-block blocks only, so that what it makes stays as it is.)
    using Reader = std::function<Block(int, int, int)>;
    [[nodiscard]] bool canSurvive(Block block, int x, int y, int z, const Reader& at) const;
    // The whole rule (BlockState.canSurvive of every class that has one): rails, repeaters, dust, plates, levers, ladders, carpets, lanterns, vines ...
    // ponytail: a crop's or a mushroom's need of light is not asked.
    [[nodiscard]] bool stands(Block block, int x, int y, int z, const Reader& at) const;
    // The state `block` at (x, y, z) must become when a neighbour changed: itself, or air if it cannot stay any more.
    [[nodiscard]] Block afterNeighborChange(Block block, int x, int y, int z, const Reader& at) const;
    // A block that is the lower half of a two-block-high block (tall grass, a door ...); its upper half is `upperHalf(block)`.
    [[nodiscard]] bool isLowerHalf(Block block) const;
    [[nodiscard]] Block upperHalf(Block lower) const;
    [[nodiscard]] bool isDoubleHalf(Block block) const;  // lower or upper
    // A plant that needs soil under it (flowers, grass, saplings, crops ...).
    [[nodiscard]] bool needsSoil(Block block) const;
    // A torch (standing or on a wall), which needs a full block to rest against.
    [[nodiscard]] bool isTorch(Block block) const;
    // CrossCollisionBlock.updateShape: a pane, iron bars or a fence with its north/east/south/west set to what is beside it (IronBarsBlock.attachsTo,
    // FenceBlock.connectsTo), and stairs with their corner `shape` (StairBlock.getStairsShape); any other block as it is; walls (WallBlock.getUpdatedState: none/low/tall sides and the post). ponytail: "sturdy" is a full collision box.
    [[nodiscard]] Block withConnections(Block block, int x, int y, int z, const Reader& at) const;
    [[nodiscard]] bool joins(Block b) const { return (join_[static_cast<std::size_t>(registry_->state(b).block)] & (kBars | kFence | kGate | kStairs | kWall)) != 0; }
    // StructureTemplate.updateShapeAtEdge: wherever one of the `placed` blocks (a tree, a template) meets one that is not, both look whether they
    // still hold and join. The order is the game's (a vine taken away decides what the one under it finds): along z, then y, then x.
    void updateShapeAtEdge(const std::vector<std::array<int, 3>>& placed, const Reader& at, const std::function<void(int x, int y, int z, Block)>& set) const;
    // MossyCarpetBlock.getUpdatedState: a pale moss carpet's arms, up every wall beside it (`anew`, and always for the one on the ground) or only
    // those it has that still hold; tall where the piece above goes on.
    [[nodiscard]] Block mossyCarpetArms(Block carpet, int x, int y, int z, const Reader& at, bool anew) const;

    // The game's own answers for each state (block-behaviours.json). Faces: 0 east, 1 west, 2 up, 3 down, 4 south, 5 north.
    enum Hold : std::uint8_t { kFull = 0, kCenter = 1, kRigid = 2 };  // (SupportType)
    [[nodiscard]] bool sturdy(Block b, int face, Hold hold = kFull) const;  // BlockState.isFaceSturdy
    [[nodiscard]] bool solid(Block b) const { return (traits(b) & kSolid) != 0; }                    // BlockState.isSolid
    [[nodiscard]] bool conductor(Block b) const { return (traits(b) & kConductor) != 0; }            // BlockState.isRedstoneConductor
    [[nodiscard]] bool signalSource(Block b) const { return (traits(b) & kSignalSource) != 0; }      // BlockState.isSignalSource
    [[nodiscard]] bool analogOutput(Block b) const { return (traits(b) & kAnalog) != 0; }            // BlockState.hasAnalogOutputSignal
    // NoteBlockInstrument of a block under a note block ("harp", "bass", a head's "zombie" ...).
    [[nodiscard]] const std::string& instrument(Block b) const;
    // The two states hold up, carry and give the same: a change from one to the other is nothing to what leans on it.
    [[nodiscard]] bool sameTraits(Block a, Block b) const { return traits(a) == traits(b); }
    [[nodiscard]] bool attaches(Block b, int face) const;  // MultifaceBlock.canAttachTo

private:
    // The low 18 bits: a sturdy face each (down, up, north, south, west, east), full, then centre, then rigid.
    enum : std::uint32_t { kSolid = 1u << 18, kConductor = 1u << 19, kSignalSource = 1u << 20, kAnalog = 1u << 21 };  // (from bit 22: the instrument)
    std::vector<std::string> instruments_;
    [[nodiscard]] std::uint32_t traits(Block b) const {
        const std::size_t i = stateId(b);
        return i < traitOf_.size() ? traitKinds_[traitOf_[i]] : 0;
    }
    std::vector<std::uint16_t> traitOf_;     // per state: which of traitKinds_ (a few hundred at most)
    std::vector<std::uint32_t> traitKinds_;
    enum class Rule : std::uint8_t {
        None, Plant, BelowFull, BelowRigid, BelowCenter, BelowPlate, Rail, BelowSolid, BelowAny, BehindFull, BehindSolid, AboveCenter, AboveFull, Attached, Bell, Wire, Lantern, Door, Cocoa,
        CactusFlower, Mushroom, Water, SeaPickle, Seagrass, SmallDripleaf, Tagged, Bamboo, BigDripleaf, BigDripleafStem, SugarCane, Cactus, ChorusPlant, ChorusFlower, GrowDown, GrowUp,
        Vine, Multiface, HangingMoss, Snow, Scaffolding, Spike, MossyCarpet, Farmland, Path, Tripwire
    };
    std::vector<Rule> rule_;                             // per block index
    std::map<std::string, std::vector<std::uint8_t>> tags_;  // the supports_... tags the rules read
    [[nodiscard]] bool in(const char* tag, Block b) const {
        const auto it = tags_.find(tag);
        return it != tags_.end() && it->second[static_cast<std::size_t>(registry_->state(b).block)] != 0;
    }
    [[nodiscard]] int scaffoldDistance(int x, int y, int z, const Reader& at) const;
    enum class Soil : std::uint8_t { None, Vegetation, Crops, Dry, Own };  // Own: the block's own supports_<name> tag
    const BlockRegistry* registry_ = nullptr;
    std::vector<Soil> soil_;                  // per block index
    std::vector<std::uint8_t> halfProperty_;  // per block index: 1 if it has a half = lower/upper
    std::vector<std::uint8_t> torchKind_;     // per block index: 1 a torch standing on the block below, 2 a wall torch hanging on the block behind it
    std::vector<std::uint8_t> vegetationTag_, cropsTag_, dryTag_, wallPostOverride_;  // per block index: 1 if the tag holds it
    enum : std::uint8_t { kBars = 1, kFence = 2, kGate = 4, kWall = 8, kNoJoin = 16, kWoodenFence = 32, kStairs = 64 };  // (isExceptionForConnection: kNoJoin)
    std::vector<std::uint8_t> join_;  // per block index: how it takes part in panes, fences and stairs joining up
    std::vector<std::uint8_t> atEdge_;  // per block index: 1 if updateShapeAtEdge asks it (plants, vines and what joins; not what waits for a tick)
    std::map<std::size_t, std::vector<std::uint8_t>> ownTags_;     // Soil::Own blocks: their supports_<name> tag
};

}  // namespace falcon
