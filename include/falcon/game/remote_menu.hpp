#pragma once

#include "falcon/net/protocol_data.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/menu.hpp"
#include "falcon/world/recipes.hpp"

#include <map>
#include <memory>
#include <set>
#include <string>

namespace falcon {

// The containers of a server that Falcon can show: a chest, a barrel, an ender chest or a shulker box (rows of nine), a dispenser or dropper (3 x 3), a hopper, a furnace, a blast
// furnace, a smoker, a crafting table, an anvil, an enchanting table and a villager's trades. Each is drawn from the game's own picture, with slots where the game puts them.
enum class RemoteMenuKind { Chest, Shulker, Dispenser, Hopper, Furnace, BlastFurnace, Smoker, Crafting, Anvil, Enchanting, Merchant, Stonecutter, Grindstone, Smithing, BrewingStand, Loom, Cartography, Horse, Beacon, Crafter };

// What a server tells of the recipes of its stations (update_recipes): the stonecutter's in its own order (a button's number is the place among those for
// the input), and the items a slot takes ("smithing_base", "smithing_template", "smithing_addition").
struct StationRecipes {
    std::vector<CookingRecipe> cuts;
    std::map<std::string, std::set<Item>> accepts;
};

// The kind (and for a chest the number of rows) of a menu type of the game's registry ("generic_9x3", "furnace", ...); false for a type that is not shown ("brewing_stand").
[[nodiscard]] bool remoteMenuKindOf(const std::string& typeName, RemoteMenuKind& kind, int& rows);

// (The same windows are used for the blocks of a world played here: then `storage` is the block's own container, and a crafting table or a furnace works things out itself, see below.)
//
// A menu whose contents are the server's: the slots of the container then the player's own 27 and the hotbar, numbered as the server numbers them. A click is played out here at
// once by the menu's own rules (which are the game's) and told to the server (the onClicked hook); what the server says about a slot overwrites it. A result slot (a furnace's, a
// crafting table's) takes nothing put in.
class RemoteMenu final : public ContainerMenu {
public:
    // `storage` (not null): the slots of the container are those of this container (a chest of the world, a double chest as one), not a copy that a server fills.
    // `local`: no server: a crafting table works out its result itself and gives the grid back when closed.
    RemoteMenu(MenuPlayer player, RemoteMenuKind kind, int rows, int containerId, Container* storage = nullptr, bool local = false);

    [[nodiscard]] int containerId() const { return containerId_; }
    [[nodiscard]] RemoteMenuKind kind() const { return kind_; }
    [[nodiscard]] int rows() const { return rows_; }
    [[nodiscard]] int containerSlots() const { return containerSlots_; }
    [[nodiscard]] int imageHeight() const;
    [[nodiscard]] int imageWidth() const { return kind_ == RemoteMenuKind::Merchant ? 276 : kind_ == RemoteMenuKind::Beacon ? 230 : 176; }

    // The server says what a slot holds (the menu's own numbering). When it is one of the player's slots, the number of that slot in the Inventory is returned (so that what the
    // game keeps about the inventory can follow); otherwise -1.
    int setFromServer(int menuSlot, ItemStack stack);
    // The numbers a menu shows (ContainerData): a furnace's burn time left, its total, cooking progress and its total; an anvil's cost; an enchanting table's three costs, the seed and
    // the clue of each of the three (which enchantment, which level).
    // On a server, a loom's and a stonecutter's one number is the button that is chosen (-1 for none).
    void setData(int index, int value) {
        if (index >= 0 && index < kDataSize) data_[index] = value;
        if (index == 0 && ofServer_) (kind_ == RemoteMenuKind::Stonecutter ? selectedCut_ : selectedPattern_) = value;
    }
    [[nodiscard]] int data(int index) const { return index >= 0 && index < kDataSize ? data_[index] : 0; }
    static constexpr int kDataSize = 12;
    // JukeboxMenu: a chest on a jukebox; data 0 is the playlist's place in it (-1: none yet). The slot whose disc plays next, or -1.
    bool jukebox = false;
    [[nodiscard]] int playingNext() { return jukebox ? nextPlaylistDisc(*store_, data_[0]) : -1; }

    // What the window of a menu can ask of the game around it: the player's experience level, the name typed into an anvil, a button pressed in an enchanting table.
    std::function<int()> experienceLevel;
    std::function<void(const std::string&)> onRename;
    std::function<void(int)> onButton;
    std::function<void(int)> onSelectTrade;  // an offer of a villager is chosen
    // A beacon's confirm button (ServerboundSetBeaconPacket): the powers chosen, each an effect's number + 1 (0: none), like the menu's data 1 and 2;
    // data 0 is the pyramid's levels.
    std::function<void(int primary, int secondary)> onBeacon;

    // A crafter (CrafterMenu, played here only): data 0-8 is 1 for a grid slot switched off, data 9 is 1 while it has redstone power; the last
    // slot shows what the grid would make and cannot be touched. `onSlotSwitched` tells the block.
    std::function<void(int slot, bool off)> onSlotSwitched;
    void switchSlot(int slot, bool off);  // only an empty slot goes off
    void refreshCrafter();                // the grid changed: the preview follows

    // A villager's window (RemoteMenuKind::Merchant): the offers it makes and how far it is in its levels.
    std::vector<net::TradeOffer> offers;
    int traderLevel = 0, traderXp = 0;
    bool showProgress = false;

    // A furnace that the game runs here: what its fuel slot and shift-click accept (AbstractFurnaceMenu.isFuel / canSmelt), and what happens when something is taken out of the output (the
    // player is paid the experience of what was made). Unset (a server's furnace): anything goes into the input and the fuel slots.
    std::function<bool(const ItemStack&)> isFuel;
    std::function<bool(const ItemStack&)> canSmelt;
    [[nodiscard]] int groundOff() const { return groundOff_; }  // what the enchantments the grindstone last took off were worth
    bool quickTaking = false;  // (during onOutputTaken: with a shift click)
    std::function<void()> onOutputTaken;  // (a villager's window played here: the result was taken, the trade is made)

    // The stonecutter, the loom, the grindstone, the smithing table and the cartography table of a server: what they make comes from the server, and so
    // does what it takes and offers (`recipes`: null for none told, the game's own then). Their inputs are the server's to give back.
    void setOfServer(std::shared_ptr<const StationRecipes> recipes);
    // A stonecutter (StonecutterMenu): the recipes for what is in the input, in the game's order; the chosen one (-1 for none).
    [[nodiscard]] const std::vector<const CookingRecipe*>& cuts() const { return cuts_; }
    [[nodiscard]] int selectedCut() const { return selectedCut_; }
    bool selectCut(int index);  // clickMenuButton: false for a number with no recipe
    void cutTaken();            // the result was taken: one of the input is used and the result made again
    // A loom (LoomMenu): the patterns the buttons offer for what is in the pattern slot (`loomPatternsFor`: set by the session,
    // the banner_pattern tag's), the chosen one (-1 for none), and whether the banner has its six layers already (the error).
    std::function<std::vector<std::string>(const ItemStack& patternItem)> loomPatternsFor;
    // A cartography table (CartographyTableMenu, played here only): what the map and the paper, empty map or glass pane make (set by the session).
    std::function<ItemStack(const ItemStack& map, const ItemStack& additional)> cartographyResult;
    [[nodiscard]] const std::vector<std::string>& loomPatterns() const { return loomPatterns_; }
    [[nodiscard]] int selectedPattern() const { return selectedPattern_; }
    bool selectPattern(int index);  // clickMenuButton
    [[nodiscard]] bool loomFull() const;
    // A grindstone or a smithing table: the result was taken (the inputs are used); can a slot of theirs take this.
    void stationTaken();
    [[nodiscard]] const std::string& smithed() const { return smithed_; }  // the smithing recipe whose result shows ("rib_armor_trim_smithing_template_smithing_trim")
    // An anvil played here (AnvilMenu): the name typed in the box (the result is worked out again), what mends what (the item's
    // repairable component: set by the session), and the result taken (the inputs are used; the session pays the levels first).
    void setAnvilName(const std::string& name);
    void anvilTaken();
    std::function<bool(const ItemStack& item, const ItemStack& material)> isRepairItem;
    std::function<std::string(const ItemStack&)> hoverName;
    // An enchanting table played here (EnchantmentMenu): the bookshelves round it and the player's enchantment seed (set by the session);
    // the offers are worked out again whenever the item or the lapis change, or after enchanting (refreshEnchanting).
    std::function<int()> bookshelves;
    std::function<std::int32_t()> enchantmentSeed;
    void refreshEnchanting();
    [[nodiscard]] bool localEnchanting() const { return localEnchanting_; }
    [[nodiscard]] bool localCrafting() const { return localCrafting_; }  // the name an item shows (the language's, or its custom name)
    [[nodiscard]] bool stationAccepts(int slot, const ItemStack& stack) const;
    [[nodiscard]] bool stationError() const;  // the inputs make nothing (the screen's red cross)

    ItemStack quickMoveStack(int index) override;
    void slotsChanged() override;
    void removed() override;

private:
    RemoteMenuKind kind_;
    int rows_;
    int containerId_;
    int containerSlots_ = 0;
    void bindContainer(Container* storage);
    ItemStack quickMoveLocal(int index);
    void updateCraftingResult();
    std::vector<ItemStack> crafterSeen_;  // (the grid the preview was made from)

    Container* store_ = nullptr;  // the container the first containerSlots_ slots show
    SimpleContainer owned_;       // what a server's menu fills (store_ points here unless there is a storage)
    SimpleContainer craftSlots_{9};
    ResultContainer resultSlots_;
    bool localCrafting_ = false;
    void updateCuts();
    void updateLoom();
    void setupLoomResult(const std::string& pattern);
    std::vector<std::string> loomPatterns_;
    int selectedPattern_ = -1;
    void updateStation();
    void updateAnvil();
    bool localAnvil_ = false;
    bool localEnchanting_ = false;
    bool localBeacon_ = false;
    std::string anvilName_;
    bool anvilNameSet_ = false;
    int repairItemCountCost_ = 0;
    Item anvilFor_ = Item::Air;
    int groundOff_ = 0;
    std::string smithed_;
    SimpleContainer stationIn_{3};  // a grindstone's two inputs, or a smithing table's template, base and addition
    void setupCutResult();
    [[nodiscard]] std::vector<const CookingRecipe*> cutsOf(Item item) const;
    bool ofServer_ = false;
    std::shared_ptr<const StationRecipes> stationRecipes_;
    SimpleContainer cutInput_{1};
    Item cutFor_ = Item::Air;  // the item the list was made for
    std::vector<const CookingRecipe*> cuts_;
    std::shared_ptr<const RecipeManager> cutRecipes_;  // (keeps the recipes cuts_ points into)
    int selectedCut_ = -1;
    bool updating_ = false;
    int data_[kDataSize] = {};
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

}  // namespace falcon
