#pragma once

#include "falcon/assets/nbt.hpp"
#include "falcon/world/inventory.hpp"
#include "falcon/world/recipes.hpp"

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace falcon {

// The blocks that hold items (the game's block entities with a container): what each one is, and so how many slots it has and which window it opens.
// Sign, Banner and Pot (a decorated pot's sherds) hold no items: their block entity data (`BlockStorage::data`), kept here so it is saved and goes with the block; storageKindOf never
// names them (they are no containers).
enum class StorageKind : std::uint8_t { None, Chest, EnderChest, Barrel, Shulker, Hopper, Dispenser, Furnace, BlastFurnace, Smoker, BrewingStand, Sign, Banner, Pot, Jukebox, Brushable, Beacon, Bookshelf, Conduit, Lectern, Shelf, Campfire, Spawner, PotentSulfur, Skull, Statue, Vault, Command, Structure, Jigsaw };

// The kind of a block by its name ("chest", "trapped_chest", "barrel", "red_shulker_box", "hopper", "dropper", "blast_furnace" ...); None for any other block.
[[nodiscard]] StorageKind storageKindOf(std::string_view blockName);
// The same with the blocks that keep something but no slots of things a hopper reaches: signs, banners, spawners, campfires, pots ...
[[nodiscard]] StorageKind blockEntityKindOf(std::string_view blockName);
[[nodiscard]] int storageSlotCount(StorageKind kind);
// The slot of a chiseled bookshelf under a point of its front face, as Horizon (hit_slot) works it out: u across the face in 0..1 (0 at its left as one faces it), y up in 0..1; slots 0-2 are the top row.
[[nodiscard]] int chiseledBookshelfSlot(double u, double y);
// ChiseledBookShelfBlock.getAnalogOutputSignal: lastInteractedSlot + 1, so 0 when none was touched (-1), else 1 to 6 for the slot last changed.
[[nodiscard]] int chiseledBookshelfSignal(int lastSlot);
// JukeboxBlockEntity.findNextPlaylistPosition: the next slot after `from` (-1: from the start) with a music disc, round to `from` itself; -1 for none.
[[nodiscard]] int nextPlaylistDisc(Container& items, int from);
// ShelfBlock.getAnalogOutputSignal: a bitmask of the occupied slots (slot 0 is 1, slot 1 is 2, slot 2 is 4), read from the shelf's back.
[[nodiscard]] int shelfSignal(Container& items);
// The slot of a shelf (three, left to right as one faces its front) under u across that face, in 0..1.
[[nodiscard]] int shelfSlot(double u);
// ShelfRenderer: the world (dx, dz) of a shelf's item from its block's centre, for `facing` (0 N, 1 E, 2 S, 3 W) and the slot: a quarter block back
// from the centre, slot 0 on the viewer's left as one faces the front.
[[nodiscard]] std::array<double, 2> shelfItemOffset(int facing, int slot);
// Whether a block is a shelf (oak_shelf and the other wood types, not shelf_mushroom).
[[nodiscard]] bool isShelfBlock(std::string_view blockName);
// BaseSpawner's own settings from its NBT, with the game's defaults.
struct SpawnerRules {
    int minDelay = 200, maxDelay = 800, count = 4, maxNearby = 6, playerRange = 16, range = 4;
};
[[nodiscard]] SpawnerRules spawnerRules(const NbtTag& data);
// BaseSpawner.delay: the next mob, one of SpawnPotentials by weight (`roll` 0..1), becomes SpawnData. Nothing changes without a list.
void nextSpawnerMob(NbtTag& data, float roll);
// SpawnData.CustomSpawnRules.isValidPosition; null when the spawner has none (the mob's own rules hold).
[[nodiscard]] std::optional<bool> spawnerLightAllows(const NbtTag& data, int sky, int block);

// PotentSulfurBlock.validBlockState: the geyser's state from what is round it. With no water on it, dry; on lava (a source, when it is one that
// flows) it spouts without end; on magma it is dormant between eruptions; else wet, giving off gas.
[[nodiscard]] std::string_view geyserState(std::string_view current, bool waterAbove, std::string_view below, bool belowFlowing);
// PotentSulfurBlockEntity.findNoxiousGasSourceBlock: how far above the sulfur its gas comes out: the first block, at most five up, that is not
// more water and lets gas through; 0 when something stops it first. `waterSource` and `passable` take the height above the sulfur.
[[nodiscard]] int geyserSource(const std::function<bool(int)>& waterSource, const std::function<bool(int)>& passable);

// ConduitBlockEntity.updateShape, relative to the conduit: 0 unless the 27 blocks round it (the middle one too) are all water; else the frame blocks in
// the three 5x5 rings of the cube round it (42 at most). The conduit is active from 16; it hunts from 42.
[[nodiscard]] int conduitFrameCount(const std::function<bool(int, int, int)>& water, const std::function<bool(int, int, int)>& frame);
[[nodiscard]] inline bool isFurnaceKind(StorageKind kind) { return kind == StorageKind::Furnace || kind == StorageKind::BlastFurnace || kind == StorageKind::Smoker; }
// What a furnace of this kind cooks (RecipeType.SMELTING / BLASTING / SMOKING).
[[nodiscard]] CookingKind cookingKindOf(StorageKind kind);
// LecternBlockEntity.getRedstoneSignal: the signal a lectern with this book gives at this page (0 with no book: the caller says so). The page
// is the place in the book: 1 to 15 (`floor(page / (pages - 1) * 14) + 1`, a one-page book always 15).
[[nodiscard]] int lecternSignal(const ItemStack& book, int page);
// The text of each page of a book on a lectern (written_book_content, else writable_book_content): a string page as it is, a compound page's raw or text. Empty for no pages.
[[nodiscard]] std::vector<std::string> lecternPages(const ItemStack& book);
// The page the reader's arrows give: `delta` pages on from `page`, stopped at the first and the last page.
[[nodiscard]] int lecternTurn(const ItemStack& book, int page, int delta);
// BookSignScreen: the title box takes 15 characters and Sign sends getValue().trim(); "" when blank (the button is off). ponytail: code points, where Java counts UTF-16 units (a character past U+FFFF counts once here, twice there).
[[nodiscard]] std::string bookSignTitle(std::string_view typed);

// FlowerPotBlock: the potted block a plant makes in an empty pot ("potted_" and the item's name, but azalea's is potted_azalea_bush), and the item a potted
// block gives back ("" for a block that is no potted plant).
[[nodiscard]] std::string pottedBlockName(std::string_view item);
[[nodiscard]] std::string pottedPlantItem(std::string_view potted);
// LayeredCauldronBlock / CauldronBlock.useItemOn: what a held item does to a cauldron block, "" for nothing. "fill": a bucket of water, lava or powder snow
// fills any cauldron (what was in it is gone); "empty": an empty bucket takes what a cauldron holds, if that is a bucketful; "take": a glass bottle takes a level of it; "put": a potion goes in (only water does; the level is the session's).
[[nodiscard]] std::string_view cauldronAction(std::string_view block, std::string_view item);

// Two containers read as one (CompoundContainer): a double chest, the first half's slots then the second's.
class CompoundContainer final : public Container {
public:
    CompoundContainer(Container& first, Container& second) : first_(first), second_(second) {}
    [[nodiscard]] int size() const override { return first_.size() + second_.size(); }
    ItemStack& item(int slot) override { return slot < first_.size() ? first_.item(slot) : second_.item(slot - first_.size()); }
    void setChanged() override {
        first_.setChanged();
        second_.setChanged();
    }

private:
    Container& first_;
    Container& second_;
};

// The powers a beacon gives (BeaconBlockEntity.BEACON_EFFECTS): four tiers, an effect's name and its number in the mob_effect registry + 1 (BeaconMenu.encodeEffect).
struct BeaconPower {
    const char* name;
    int code;
};
inline constexpr BeaconPower kBeaconTiers[4][2] = {{{"speed", 1}, {"haste", 3}}, {{"resistance", 11}, {"jump_boost", 8}}, {{"strength", 5}, {}}, {{"regeneration", 10}, {}}};
[[nodiscard]] inline const char* beaconPowerName(int code) {
    for (const auto& tier : kBeaconTiers) {
        for (const BeaconPower& p : tier) {
            if (p.name != nullptr && p.code == code) return p.name;
        }
    }
    return nullptr;
}

// What a furnace keeps besides its three slots (AbstractFurnaceBlockEntity): the fuel burning, the cooking, and the recipes it has made that the player is owed experience for.
struct FurnaceState {
    int litTimeRemaining = 0;  // ticks of burning left
    int litTotalTime = 0;      // what the fuel that is burning gave (the flame's height)
    int cookingProgress = 0;
    int cookingTotalTime = 0;
    std::map<std::string, int> recipesUsed;  // recipe id -> how many were made since the output was last taken
    int lastInput = -1;                      // the item in the input slot at the last tick (a new kind starts the cooking over); not saved
};

// What a brewing stand keeps besides its five slots (BrewingStandBlockEntity): blaze powder's charges left, the brew's ticks left and what it brews with.
struct BrewingState {
    int fuel = 0;
    int brewTime = 0;
    Item ingredient = Item::Air;
    bool bottles[3] = {};  // the bottles the block shows (has_bottle_0..2); not saved
};

// (Beacon: no items; `data` holds the powers chosen, {primary, secondary}, each an effect's number + 1.)
// The contents of one block of the world.
struct BlockStorage {
    explicit BlockStorage(StorageKind k) : kind(k), items(storageSlotCount(k)) {}
    StorageKind kind;
    SimpleContainer items;  // a furnace: 0 what is cooked, 1 the fuel, 2 the output
    FurnaceState furnace;
    BrewingState brewing;  // a brewing stand: 0-2 the bottles, 3 the ingredient, 4 the fuel
    std::uint16_t disabledSlots = 0;  // a crafter's (a Dispenser here): bit i set, grid slot i is switched off
    // A campfire: how long each of its four foods has cooked, and how long it takes. A spawner: timer[0] is the ticks to its next go (its mob is data's "id").
    std::array<int, 4> timer{}, timerTotal{};
    float spin = 0.0f, spinO = 0.0f;  // a spawner's mob turning in its cage, degrees now and a tick ago; not saved
    std::int64_t was = 0;  // what it held as it came with the world (storageSum; 0: put there since): the same still, and the game's files need not hear of it
    NbtTag data = NbtTag::compound();  // a sign's text ({front_text, back_text, is_waxed}), a banner's {patterns}, a decorated pot's {sherds: back, left, right, front item ids}
};

// CrafterBlockEntity.canPlaceItem: whether an item put in by a hopper or a dropper may go into this slot of a crafter's grid: not into one switched
// off or full, and into a filled one only when no later open slot is empty or holds less of the same (the items are spread over the pattern).
[[nodiscard]] bool crafterTakes(BlockStorage& crafter, int slot, const ItemStack& stack);
// Its comparator signal: the slots that hold something or are switched off.
[[nodiscard]] int crafterSignal(BlockStorage& crafter);

// Every such block that has been used or filled, by position. Saved with the world.
// The mob of a spawner, from its block entity's data (SpawnData.entity.id, as the game keeps it) without the namespace; empty: none.
[[nodiscard]] std::string spawnerMob(const NbtTag& data);
void setSpawnerMob(NbtTag& data, const std::string& id);

// The `container` component (ItemContainerContents): what a shulker box carries as an item, [{slot, item}]; empty when nothing is in it.
[[nodiscard]] std::string containerComponent(SimpleContainer& items);
[[nodiscard]] std::vector<std::pair<int, ItemStack>> containerContents(const ItemStack& stack);

// One of BlockStorages::toNbt's compounds as a number, never 0; without a spawner's countdown, and its own mark.
[[nodiscard]] std::int64_t storageSum(const NbtTag& storage);

class BlockStorages {
public:
    using Pos = std::array<int, 3>;
    // The storage of the block at `pos`, made empty if there is none yet (or if the block there is another kind now).
    BlockStorage& ensure(const Pos& pos, StorageKind kind);
    [[nodiscard]] BlockStorage* find(const Pos& pos);
    // Takes it out (a broken block); null if there is none.
    std::unique_ptr<BlockStorage> take(const Pos& pos);
    [[nodiscard]] std::map<Pos, std::unique_ptr<BlockStorage>>& all() { return storages_; }
    [[nodiscard]] std::size_t size() const { return storages_.size(); }
    void clear() { storages_.clear(); }

    // A list of compounds ({x, y, z, kind, items, furnace}); fromNbt replaces everything with what such a list holds (a stack of an item this game does not know is skipped).
    [[nodiscard]] NbtTag toNbt() const;
    void fromNbt(const NbtTag& list);
    void markAsWas(const Pos& pos);  // BlockStorage::was, as it is now

private:
    [[nodiscard]] static NbtTag oneToNbt(const Pos& pos, BlockStorage& storage);
    std::map<Pos, std::unique_ptr<BlockStorage>> storages_;
};

// The burn time of a stack as fuel in a furnace of this kind (0 if it is not a fuel): a blast furnace and a smoker burn it twice as fast (the "fast_cooking" blocks).
[[nodiscard]] int fuelBurnTicks(const ItemStack& stack, StorageKind kind);
// AbstractFurnaceBlockEntity.canPlaceItem for the fuel slot (holding `there`): what burns, and one empty bucket.
[[nodiscard]] bool furnaceTakesFuel(const ItemStack& there, const ItemStack& fuel);

struct FurnaceTickResult {
    bool litChanged = false;  // the fire went out or was lit: the block's `lit` property follows
    bool lit = false;
};
// AbstractFurnaceBlockEntity.serverTick: one game tick of a furnace. `recipes` may be null (nothing is cooked).
FurnaceTickResult tickFurnace(BlockStorage& storage, const RecipeManager* recipes);

// The experience owed for what a furnace made (AbstractFurnaceBlockEntity.getRecipesToAwardAndPopExperience): the sum of each recipe's experience times how often it was used,
// the fractional part kept with that chance (`random` is a number in [0, 1)); the list of used recipes is cleared.
[[nodiscard]] int collectFurnaceExperience(FurnaceState& state, const RecipeManager* recipes, float random);

}  // namespace falcon
