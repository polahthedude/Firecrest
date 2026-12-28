#include "falcon/game/remote_menu.hpp"

#include "falcon/world/brewing.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/maps.hpp"

#include <cstdlib>

namespace falcon {

namespace {

// A slot that only gives (a furnace's output, a crafting table's result).
class ResultOnlySlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
};

// A furnace's fuel slot: only a fuel (or an empty bucket, to swap with a lava bucket) goes in.
class FuelSlot final : public Slot {
public:
    FuelSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override {
        if (!menu_.isFuel) return true;
        return menu_.isFuel(stack) || (stack.type().name == "bucket" && getItem().type().name != "bucket");
    }

private:
    const RemoteMenu& menu_;
};

// A furnace's output: nothing goes in; taking from it pays the experience of what was made.
class FurnaceOutputSlot final : public CraftedSlot {
public:
    FurnaceOutputSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : CraftedSlot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
    void onTake(const MenuPlayer& player, const ItemStack& taken) override {
        if (menu_.kind() != RemoteMenuKind::Merchant) tellCrafted(player, taken);  // (a trade is not a craft)
        Slot::onTake(player, taken);
        if (menu_.onOutputTaken) menu_.onOutputTaken();
    }

private:
    const RemoteMenu& menu_;
};

// A shulker box takes anything but another shulker box.
class ShulkerSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override {
        const std::string& name = stack.type().name;
        return name.size() < 11 || name.compare(name.size() - 11, 11, "shulker_box") != 0;
    }
};

// An anvil's result: it can be taken when the player has the levels it costs (or builds freely).
class AnvilResultSlot final : public Slot {
public:
    AnvilResultSlot(Container& owner, int slotNumber, int px, int py, RemoteMenu& menu, bool local) : Slot(owner, slotNumber, px, py), menu_(menu), local_(local) {}
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
    [[nodiscard]] bool mayPickup(const MenuPlayer& player) const override { return player.infiniteMaterials || (menu_.experienceLevel && menu_.experienceLevel() >= menu_.data(0) && menu_.data(0) > 0); }
    void onTake(const MenuPlayer& player, const ItemStack& taken) override {
        if (local_) menu_.anvilTaken();
        Slot::onTake(player, taken);
    }

private:
    RemoteMenu& menu_;
    bool local_;
};

// An enchanting table's slots: the thing to enchant (one at a time) and the lapis (nothing else goes there).
class OneItemSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] int maxStackSize() const override { return 1; }
};
// BeaconMenu.PaymentSlot: one of the beacon_payment_items.
class BeaconPaymentSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override {
        if (stack.isEmpty()) return false;
        const std::string& n = stack.type().name;
        return n == "iron_ingot" || n == "gold_ingot" || n == "emerald" || n == "diamond" || n == "netherite_ingot";
    }
    [[nodiscard]] int maxStackSize() const override { return 1; }
};
class LapisSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return !stack.isEmpty() && stack.type().name == "lapis_lazuli"; }
};

// HorseInventoryMenu's saddle slot (role 0: a saddle) and body slot (role 1: horse armour; 2: a carpet), one item each, with the empty slot's picture.
class HorseSlot final : public Slot {
public:
    HorseSlot(Container& owner, int slotNumber, int px, int py, int role) : Slot(owner, slotNumber, px, py), role_(role) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override {
        if (stack.isEmpty()) return false;
        const std::string& name = stack.type().name;
        return role_ == 0 ? name == "saddle" : role_ == 1 ? name.ends_with("_horse_armor") : role_ == 4 ? name.ends_with("_nautilus_armor") : role_ == 2 && name.ends_with("_carpet");
    }
    [[nodiscard]] int maxStackSize() const override { return 1; }
    [[nodiscard]] std::string noItemIcon() const override { return role_ == 0 ? "container/slot/saddle" : role_ == 1 ? "container/slot/horse_armor" : role_ == 4 ? "container/slot/nautilus_armor_inventory" : "container/slot/llama_armor"; }

private:
    int role_;
};

// A stonecutter's result: nothing goes in; taking it uses one of the input (StonecutterMenu's result slot).
class CutResultSlot final : public CraftedSlot {
public:
    CutResultSlot(Container& owner, int px, int py, RemoteMenu& menu) : CraftedSlot(owner, 0, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
    void onTake(const MenuPlayer& player, const ItemStack& taken) override {
        tellCrafted(player, taken);
        menu_.cutTaken();
        Slot::onTake(player, taken);
    }

private:
    RemoteMenu& menu_;
};

// A brewing stand's slots (BrewingStandMenu.PotionSlot, IngredientsSlot, FuelSlot): role 0 a bottle (one), 1 the ingredient, 2 the fuel.
class BrewSlot final : public Slot {
public:
    BrewSlot(Container& owner, int slotNumber, int px, int py, int role) : Slot(owner, slotNumber, px, py), role_(role) {}
    [[nodiscard]] bool mayPlace(const ItemStack& s) const override { return role_ == 0 ? isBrewingContainer(s) : role_ == 1 ? isBrewingIngredient(s) : isBrewingFuel(s); }
    [[nodiscard]] int maxStackSize() const override { return role_ == 0 ? 1 : Slot::maxStackSize(); }

private:
    int role_;
};

// A grindstone's or smithing table's input and result slots: what goes in is the menu's call; taking the result uses the inputs.
class StationSlot final : public CraftedSlot {
public:
    StationSlot(Container& owner, int slotNumber, int px, int py, RemoteMenu& menu, int role) : CraftedSlot(owner, slotNumber, px, py), menu_(menu), role_(role) {}
    [[nodiscard]] bool mayPlace(const ItemStack& stack) const override { return role_ >= 0 && menu_.stationAccepts(role_, stack); }
    void onTake(const MenuPlayer& player, const ItemStack& taken) override {
        if (role_ < 0) {  // (the game counts what a smithing table and a cartography table make, not a grindstone's or a loom's)
            if (menu_.kind() == RemoteMenuKind::Smithing || menu_.kind() == RemoteMenuKind::Cartography) tellCrafted(player, taken);
            if (menu_.kind() == RemoteMenuKind::Smithing && player.recipeCrafted) player.recipeCrafted(menu_.smithed(), {});
            menu_.stationTaken();
        }
        Slot::onTake(player, taken);
    }

private:
    RemoteMenu& menu_;
    int role_;  // the input's number, or -1 for the result
};

// CrafterSlot: a grid slot that is switched off takes nothing.
class CrafterSlot final : public Slot {
public:
    CrafterSlot(Container& owner, int slotNumber, int px, int py, const RemoteMenu& menu) : Slot(owner, slotNumber, px, py), menu_(menu) {}
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return menu_.data(slot) == 0; }

private:
    const RemoteMenu& menu_;
};

// NonInteractiveResultSlot: a crafter's preview is only looked at.
class PreviewSlot final : public Slot {
public:
    using Slot::Slot;
    [[nodiscard]] bool mayPlace(const ItemStack&) const override { return false; }
    [[nodiscard]] bool mayPickup(const MenuPlayer&) const override { return false; }
    [[nodiscard]] bool isHighlightable() const override { return false; }
};

}  // namespace

namespace {
bool hasEnchantments(const ItemStack& s) {
    for (const auto& [name, entry] : componentEntries(s.components)) {
        if ((name == "enchantments" || name == "stored_enchantments") && entry.find("{}") == std::string::npos) return true;
    }
    return false;
}
}  // namespace

bool remoteMenuKindOf(const std::string& typeName, RemoteMenuKind& kind, int& rows) {
    rows = 0;
    if (typeName.compare(0, 8, "generic_") == 0 && typeName.size() == 11 && typeName[8] == '9' && typeName[9] == 'x' && typeName[10] >= '1' && typeName[10] <= '6') {
        kind = RemoteMenuKind::Chest;
        rows = typeName[10] - '0';
        return true;
    }
    if (typeName == "jukebox") { kind = RemoteMenuKind::Chest; rows = 3; return true; }  // (JukeboxMenu: a chest's, and what plays next)
    if (typeName == "generic_3x3") { kind = RemoteMenuKind::Dispenser; return true; }
    if (typeName == "shulker_box") { kind = RemoteMenuKind::Shulker; return true; }
    if (typeName == "hopper") { kind = RemoteMenuKind::Hopper; return true; }
    if (typeName == "furnace") { kind = RemoteMenuKind::Furnace; return true; }
    if (typeName == "blast_furnace") { kind = RemoteMenuKind::BlastFurnace; return true; }
    if (typeName == "smoker") { kind = RemoteMenuKind::Smoker; return true; }
    if (typeName == "crafting") { kind = RemoteMenuKind::Crafting; return true; }
    if (typeName == "anvil") { kind = RemoteMenuKind::Anvil; return true; }
    if (typeName == "enchantment") { kind = RemoteMenuKind::Enchanting; return true; }
    if (typeName == "merchant") { kind = RemoteMenuKind::Merchant; return true; }
    if (typeName == "brewing_stand") { kind = RemoteMenuKind::BrewingStand; return true; }
    if (typeName == "crafter_3x3") { kind = RemoteMenuKind::Crafter; return true; }
    if (typeName == "stonecutter") { kind = RemoteMenuKind::Stonecutter; return true; }
    if (typeName == "loom") { kind = RemoteMenuKind::Loom; return true; }
    if (typeName == "grindstone") { kind = RemoteMenuKind::Grindstone; return true; }
    if (typeName == "smithing") { kind = RemoteMenuKind::Smithing; return true; }
    if (typeName == "cartography_table") { kind = RemoteMenuKind::Cartography; return true; }
    if (typeName == "beacon") { kind = RemoteMenuKind::Beacon; return true; }
    return false;
}

RemoteMenu::RemoteMenu(MenuPlayer player, RemoteMenuKind kind, int rows, int containerId, Container* storage, bool local)
    : ContainerMenu(std::move(player)), kind_(kind), rows_(rows), containerId_(containerId) {
    // The slots as the game's menus lay them out (ChestMenu, ShulkerBoxMenu, DispenserMenu, HopperMenu, AbstractFurnaceMenu, CraftingMenu): the container's, then the inventory's.
    int inventoryTop = 84;
    switch (kind) {
        case RemoteMenuKind::Chest:
            containerSlots_ = rows * 9;
            bindContainer(storage);
            for (int r = 0; r < rows; ++r) {
                for (int c = 0; c < 9; ++c) addSlot(std::make_unique<Slot>(*store_, r * 9 + c, 8 + c * 18, 18 + r * 18));
            }
            inventoryTop = 103 + (rows - 4) * 18;
            break;
        case RemoteMenuKind::Shulker:
            containerSlots_ = 27;
            bindContainer(storage);
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 9; ++c) addSlot(std::make_unique<ShulkerSlot>(*store_, r * 9 + c, 8 + c * 18, 18 + r * 18));
            }
            break;
        case RemoteMenuKind::Dispenser:
            containerSlots_ = 9;
            bindContainer(storage);
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) addSlot(std::make_unique<Slot>(*store_, r * 3 + c, 62 + c * 18, 17 + r * 18));
            }
            break;
        case RemoteMenuKind::Hopper:
            containerSlots_ = 5;
            bindContainer(storage);
            for (int i = 0; i < 5; ++i) addSlot(std::make_unique<Slot>(*store_, i, 44 + i * 18, 20));
            inventoryTop = 51;
            break;
        case RemoteMenuKind::Furnace:
        case RemoteMenuKind::BlastFurnace:
        case RemoteMenuKind::Smoker:
            containerSlots_ = 3;
            bindContainer(storage);
            addSlot(std::make_unique<Slot>(*store_, 0, 56, 17));            // what is cooked
            addSlot(std::make_unique<FuelSlot>(*store_, 1, 56, 53, *this));  // the fuel
            addSlot(std::make_unique<FurnaceOutputSlot>(*store_, 2, 116, 35, *this));  // what comes out
            break;
        case RemoteMenuKind::Anvil:  // AnvilMenu: the thing, what is added to it, and the result
            containerSlots_ = 3;
            bindContainer(storage);
            addSlot(std::make_unique<Slot>(*store_, 0, 27, 47));
            addSlot(std::make_unique<Slot>(*store_, 1, 76, 47));
            addSlot(std::make_unique<AnvilResultSlot>(*store_, 2, 134, 47, *this, local));
            if (local && storage == nullptr) {  // (played here: the result is this menu's own work)
                localAnvil_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
            }
            break;
        case RemoteMenuKind::Enchanting:  // EnchantmentMenu: the thing and the lapis
            containerSlots_ = 2;
            bindContainer(storage);
            addSlot(std::make_unique<OneItemSlot>(*store_, 0, 15, 47));
            addSlot(std::make_unique<LapisSlot>(*store_, 1, 35, 47));
            if (local && storage == nullptr) {
                localEnchanting_ = true;
                owned_.onChanged = [this] { slotsChanged(); };
            }
            break;
        case RemoteMenuKind::Merchant:  // MerchantMenu: the two things that are paid and the result, on the right of the list of offers
            containerSlots_ = 3;
            bindContainer(storage);
            addSlot(std::make_unique<Slot>(*store_, 0, 136, 37));
            addSlot(std::make_unique<Slot>(*store_, 1, 162, 37));
            addSlot(std::make_unique<FurnaceOutputSlot>(*store_, 2, 220, 37, *this));  // (taking it pays: onOutputTaken)
            break;
        case RemoteMenuKind::Stonecutter:  // StonecutterMenu: the input and the result
            containerSlots_ = 2;
            cutInput_.onChanged = [this] { slotsChanged(); };
            addSlot(std::make_unique<Slot>(cutInput_, 0, 20, 33));
            addSlot(std::make_unique<CutResultSlot>(resultSlots_, 143, 33, *this));
            break;
        case RemoteMenuKind::BrewingStand:  // BrewingStandMenu: three bottles, the ingredient, the fuel
            containerSlots_ = 5;
            bindContainer(storage);
            addSlot(std::make_unique<BrewSlot>(*store_, 0, 56, 51, 0));
            addSlot(std::make_unique<BrewSlot>(*store_, 1, 79, 58, 0));
            addSlot(std::make_unique<BrewSlot>(*store_, 2, 102, 51, 0));
            addSlot(std::make_unique<BrewSlot>(*store_, 3, 79, 17, 1));
            addSlot(std::make_unique<BrewSlot>(*store_, 4, 17, 17, 2));
            break;
        case RemoteMenuKind::Grindstone:  // GrindstoneMenu: two inputs and the result
            containerSlots_ = 3;
            stationIn_ = SimpleContainer(2);
            stationIn_.onChanged = [this] { slotsChanged(); };
            addSlot(std::make_unique<StationSlot>(stationIn_, 0, 49, 19, *this, 0));
            addSlot(std::make_unique<StationSlot>(stationIn_, 1, 49, 40, *this, 1));
            addSlot(std::make_unique<StationSlot>(resultSlots_, 0, 129, 34, *this, -1));
            break;
        case RemoteMenuKind::Loom:  // LoomMenu: the banner, the dye, the pattern item and the result
            containerSlots_ = 4;
            stationIn_ = SimpleContainer(3);
            stationIn_.onChanged = [this] { slotsChanged(); };
            addSlot(std::make_unique<StationSlot>(stationIn_, 0, 13, 26, *this, 0));
            addSlot(std::make_unique<StationSlot>(stationIn_, 1, 33, 26, *this, 1));
            addSlot(std::make_unique<StationSlot>(stationIn_, 2, 23, 45, *this, 2));
            addSlot(std::make_unique<StationSlot>(resultSlots_, 0, 143, 57, *this, -1));
            break;
        case RemoteMenuKind::Cartography:  // CartographyTableMenu: the map, the paper / empty map / glass pane, the result
            containerSlots_ = 3;
            stationIn_ = SimpleContainer(2);
            stationIn_.onChanged = [this] { slotsChanged(); };
            addSlot(std::make_unique<StationSlot>(stationIn_, 0, 15, 15, *this, 0));
            addSlot(std::make_unique<StationSlot>(stationIn_, 1, 15, 52, *this, 1));
            addSlot(std::make_unique<StationSlot>(resultSlots_, 0, 145, 39, *this, -1));
            break;
        case RemoteMenuKind::Horse:  // HorseInventoryMenu: `rows` holds the chest's columns (bits 0-2), a saddle slot (8), an armour (16), carpet (32) or nautilus armour (64) slot
            bindContainer(storage);
            // (a server's window has both slots always: one the mount has no use for is there, out of sight, so that the numbers fit)
            if (storage == nullptr) owned_ = SimpleContainer(17);
            if ((rows & 8) != 0) addSlot(std::make_unique<HorseSlot>(*store_, 0, 8, 18, 0));
            else if (storage == nullptr) addSlot(std::make_unique<HorseSlot>(*store_, 0, -9000, -9000, 3));
            if ((rows & 112) == 0 && storage == nullptr) addSlot(std::make_unique<HorseSlot>(*store_, 1, -9000, -9000, 3));
            if ((rows & 112) != 0) addSlot(std::make_unique<HorseSlot>(*store_, 1, 8, 36, (rows & 16) != 0 ? 1 : (rows & 64) != 0 ? 4 : 2));
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < (rows & 7); ++c) addSlot(std::make_unique<Slot>(*store_, 2 + r * (rows & 7) + c, 80 + c * 18, 18 + r * 18));
            }
            containerSlots_ = slotCount();
            break;
        case RemoteMenuKind::Smithing:  // SmithingMenu: the template, the base, the addition and the result
            containerSlots_ = 4;
            stationIn_.onChanged = [this] { slotsChanged(); };
            for (int i = 0; i < 3; ++i) addSlot(std::make_unique<StationSlot>(stationIn_, i, 8 + i * 18, 48, *this, i));
            addSlot(std::make_unique<StationSlot>(resultSlots_, 0, 98, 48, *this, -1));
            break;
        case RemoteMenuKind::Beacon:  // BeaconMenu: the payment, over the inventory
            containerSlots_ = 1;
            bindContainer(storage);
            addSlot(std::make_unique<BeaconPaymentSlot>(*store_, 0, 136, 110));
            localBeacon_ = local;
            inventoryTop = 137;
            break;
        case RemoteMenuKind::Crafting:
            containerSlots_ = 10;
            if (local) {  // the grid and the result are this game's own
                localCrafting_ = true;
                craftSlots_.onChanged = [this] { slotsChanged(); };
                addSlot(std::make_unique<ResultSlot>(resultSlots_, craftSlots_, 3, 3, 124, 35));
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) addSlot(std::make_unique<Slot>(craftSlots_, r * 3 + c, 30 + c * 18, 17 + r * 18));
                }
                break;
            }
            bindContainer(storage);
            addSlot(std::make_unique<ResultOnlySlot>(*store_, 0, 124, 35));
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) addSlot(std::make_unique<Slot>(*store_, 1 + r * 3 + c, 30 + c * 18, 17 + r * 18));
            }
            break;
        case RemoteMenuKind::Crafter:  // CrafterMenu: the grid; the preview comes after the player's slots
            containerSlots_ = 9;
            bindContainer(storage);
            for (int r = 0; r < 3; ++r) {
                for (int c = 0; c < 3; ++c) addSlot(std::make_unique<CrafterSlot>(*store_, r * 3 + c, 26 + c * 18, 17 + r * 18, *this));
            }
            break;
    }
    addStandardInventorySlots(*player_.inventory, kind == RemoteMenuKind::Merchant ? 108 : kind == RemoteMenuKind::Beacon ? 36 : 8, inventoryTop);
    if (kind == RemoteMenuKind::Crafter) {
        addSlot(std::make_unique<PreviewSlot>(resultSlots_, 0, 134, 35));
        refreshCrafter();
    }
}

void RemoteMenu::bindContainer(Container* storage) {
    if (storage != nullptr) {
        store_ = storage;
    } else {
        owned_ = SimpleContainer(containerSlots_);
        store_ = &owned_;
    }
}

// CraftingMenu.slotChangedCraftingGrid: the result is what the recipes make of the grid.
void RemoteMenu::updateCraftingResult() {
    if (updating_) return;
    updating_ = true;
    std::vector<ItemStack> grid;
    for (int i = 0; i < 9; ++i) grid.push_back(craftSlots_.item(i));
    ItemStack result;
    if (const auto recipes = currentRecipeManager()) {
        if (const auto match = recipes->find(CraftingInput::fromGrid(3, 3, grid)); match && (!player_.mayCraft || player_.mayCraft(match->recipeId))) result = match->result;
    }
    resultSlots_.item(0) = std::move(result);
    updating_ = false;
}

void RemoteMenu::switchSlot(int slot, bool off) {
    if (kind_ != RemoteMenuKind::Crafter || slot < 0 || slot >= 9 || (data_[slot] != 0) == off || (off && !store_->item(slot).isEmpty())) return;
    data_[slot] = off ? 1 : 0;
    if (onSlotSwitched) onSlotSwitched(slot, off);
}

void RemoteMenu::refreshCrafter() {
    if (kind_ != RemoteMenuKind::Crafter) return;
    bool same = crafterSeen_.size() == 9;
    for (int i = 0; same && i < 9; ++i) {
        const ItemStack& now = store_->item(i);
        const ItemStack& seen = crafterSeen_[static_cast<std::size_t>(i)];
        same = now.isEmpty() ? seen.isEmpty() : now.item == seen.item && now.components == seen.components;
    }
    if (same) return;
    crafterSeen_.clear();
    for (int i = 0; i < 9; ++i) crafterSeen_.push_back(store_->item(i));
    const auto recipes = currentRecipeManager();
    const auto match = recipes ? recipes->find(CraftingInput::fromGrid(3, 3, crafterSeen_)) : std::nullopt;
    resultSlots_.item(0) = match ? match->result : ItemStack();
}

void RemoteMenu::setOfServer(std::shared_ptr<const StationRecipes> recipes) {
    ofServer_ = true;
    stationRecipes_ = std::move(recipes);
}

void RemoteMenu::slotsChanged() {
    if (localCrafting_) updateCraftingResult();
    if (kind_ == RemoteMenuKind::Stonecutter) updateCuts();
    if (kind_ == RemoteMenuKind::Grindstone || kind_ == RemoteMenuKind::Smithing) updateStation();
    if (kind_ == RemoteMenuKind::Loom) updateLoom();
    if (kind_ == RemoteMenuKind::Cartography && !ofServer_) {  // CartographyTableMenu.setupResultSlot
        resultSlots_.item(0) = stationIn_.item(0).isEmpty() || stationIn_.item(1).isEmpty() || !cartographyResult ? ItemStack()
                                                                                                                   : cartographyResult(stationIn_.item(0), stationIn_.item(1));
    }
    if (localAnvil_) updateAnvil();
    if (localEnchanting_) refreshEnchanting();
}

// EnchantmentMenu.slotsChanged: three costs from the bookshelves (the player's seed), and for each a clue: one of the enchantments it would
// give (data 4-6: its place in the table's list; 7-9: its level).
void RemoteMenu::refreshEnchanting() {
    for (int i = 0; i < 3; ++i) data_[i] = 0, data_[4 + i] = -1, data_[7 + i] = -1;
    const ItemStack item = owned_.item(0);
    const auto enchantments = currentEnchantments();
    if (item.isEmpty() || item.type().enchantability <= 0 || isEnchanted(item) || !enchantments || !enchantmentSeed) return;
    const int shelves = bookshelves ? bookshelves() : 0;
    const std::int32_t seed = enchantmentSeed();
    worldgen::LegacyRandomSource random(seed);
    for (int j = 0; j < 3; ++j) {
        data_[j] = Enchantments::tableCost(random, j, shelves, item);
        if (data_[j] < j + 1) data_[j] = 0;
    }
    for (int k = 0; k < 3; ++k) {
        if (data_[k] <= 0) continue;
        int clue = 0;  // (drawn from the list's own random, as the menu's one random goes on after getEnchantmentList reseeds it)
        const auto list = enchantments->tableList(seed, item, k, data_[k], &clue);
        if (list.empty()) continue;
        const auto& pick = list[static_cast<std::size_t>(clue)];
        const auto& order = enchantments->tableOrder();
        data_[4 + k] = static_cast<int>(std::find(order.begin(), order.end(), pick.first->id) - order.begin());
        data_[7 + k] = pick.second;
    }
}

namespace {
int repairCostOf(const ItemStack& s) {
    for (const auto& [name, entry] : componentEntries(s.components)) {
        if (name == "repair_cost") {
            const std::size_t at = entry.find_first_of("=:", entry.find("repair_cost") + 11);
            return at == std::string::npos ? 0 : std::atoi(entry.c_str() + at + 1);
        }
    }
    return 0;
}
}  // namespace

void RemoteMenu::setAnvilName(const std::string& name) {
    anvilName_ = name;
    anvilNameSet_ = true;
    updateAnvil();
}

// AnvilMenu.createResult (ponytail: no enchantments here, so no merging of them and no books): mending with the item's repair material (a
// quarter of its durability each), joining two of the same worn item (with 12 % more), renaming; the cost in levels from the work done and
// the prior work (repair_cost); 40 and more is too expensive outside creative.
void RemoteMenu::updateAnvil() {
    if (updating_) return;
    updating_ = true;
    ItemStack& resultSlot = owned_.item(2);
    const ItemStack input = owned_.item(0);
    const ItemStack addition = owned_.item(1);
    if (input.isEmpty() || input.item != anvilFor_) {  // (another item: the box shows its name again)
        anvilFor_ = input.isEmpty() ? Item::Air : input.item;
        anvilNameSet_ = false;
    }
    repairItemCountCost_ = 0;
    int cost = 0;
    ItemStack result;
    if (!input.isEmpty()) {
        result = input;
        int work = 0;
        long tax = static_cast<long>(repairCostOf(input)) + (addition.isEmpty() ? 0 : repairCostOf(addition));
        bool failed = false;
        if (!addition.isEmpty()) {
            if (result.isDamageable() && isRepairItem && isRepairItem(input, addition)) {
                int step = std::min(result.damage, result.maxDamage() / 4);
                if (step <= 0) failed = true;
                int used = 0;
                for (; step > 0 && used < addition.count; ++used) {
                    result.damage -= step;
                    ++work;
                    step = std::min(result.damage, result.maxDamage() / 4);
                }
                repairItemCountCost_ = used;
            } else {
                const bool fromBook = !enchantmentList(addition, true).empty();  // (an enchanted book: its stored enchantments)
                if (!fromBook && (result.item != addition.item || !result.isDamageable())) {
                    failed = true;
                } else {
                    if (result.isDamageable() && !fromBook) {  // two of the same worn item: what both had left, and 12 % more
                        const int left = (input.maxDamage() - input.damage) + (addition.maxDamage() - addition.damage) + result.maxDamage() * 12 / 100;
                        const int damage = std::max(0, result.maxDamage() - left);
                        if (damage < result.damage) {
                            result.damage = damage;
                            work += 2;
                        }
                    }
                    // The enchantments of the second come over: an equal level one higher, else the higher, up to the most; not when they
                    // clash with one already there (each clash costs a level) or the item cannot take them (a book takes anything).
                    const auto all = currentEnchantments();
                    const bool targetBook = input.type().name == "enchanted_book";
                    auto mine = enchantmentList(result, targetBook);
                    bool moved = false, refused = false;
                    for (const auto& [id, level] : enchantmentList(addition, fromBook)) {
                        const EnchantmentDef* def = all ? all->find(id) : nullptr;
                        if (def == nullptr) continue;
                        int have = 0;
                        for (const auto& [mid, ml] : mine) have = mid == id ? ml : have;
                        int next = have == level ? level + 1 : std::max(level, have);
                        bool fits = def->supports(input.item) || player_.infiniteMaterials || targetBook;
                        for (const auto& [mid, ml] : mine) {
                            const EnchantmentDef* other = all->find(mid);
                            if (mid != id && other != nullptr && !Enchantments::compatible(*def, *other)) {
                                fits = false;
                                ++work;
                            }
                        }
                        if (!fits) {
                            refused = true;
                            continue;
                        }
                        moved = true;
                        next = std::min(next, def->maxLevel);
                        bool set = false;
                        for (auto& [mid, ml] : mine) {
                            if (mid == id) ml = next, set = true;
                        }
                        if (!set) mine.emplace_back(id, next);
                        work += (fromBook ? std::max(1, def->anvilCost / 2) : def->anvilCost) * next;
                        if (input.count > 1) work = 40;
                    }
                    if (refused && !moved) failed = true;
                    else if (moved) setEnchantments(result, mine, targetBook);
                }
            }
        }
        if (failed) {
            result = ItemStack();
        } else {
            int renamed = 0;  // (the box starts with the item's name: until the player types, nothing is renamed)
            if (anvilNameSet_) {
                if (anvilName_.find_first_not_of(" \t") != std::string::npos) {
                    if (anvilName_ != (hoverName ? hoverName(input) : input.customName)) {
                        renamed = 1;
                        result.customName = anvilName_;
                    }
                } else if (!input.customName.empty()) {
                    renamed = 1;
                    result.customName.clear();
                }
            }
            work += renamed;
            cost = work <= 0 ? 0 : static_cast<int>(std::min<long>(tax + work, 0x7fffffff));
            if (work <= 0) result = ItemStack();
            if (renamed == work && renamed > 0 && cost >= 40) cost = 39;
            if (cost >= 40 && !player_.infiniteMaterials) result = ItemStack();
            if (!result.isEmpty()) {
                int prior = std::max(repairCostOf(result), addition.isEmpty() ? 0 : repairCostOf(addition));
                if (renamed != work || renamed == 0) prior = prior * 2 + 1;  // AnvilMenu.calculateIncreasedRepairCost
                result.components = editComponents(result.components, {}, "repair_cost", std::to_string(prior));
            }
        }
    }
    resultSlot = std::move(result);
    data_[0] = resultSlot.isEmpty() && input.isEmpty() ? 0 : cost;
    updating_ = false;
}

// AnvilMenu.onTake: the first input is used up, the material by what the mending took (or all of the second item); the session has paid the
// levels and worn the anvil (onOutputTaken) before.
void RemoteMenu::anvilTaken() {
    if (onOutputTaken) onOutputTaken();
    updating_ = true;
    owned_.item(0) = ItemStack();
    ItemStack& addition = owned_.item(1);
    if (repairItemCountCost_ > 0 && !addition.isEmpty() && addition.count > repairItemCountCost_) addition.shrink(repairItemCountCost_);
    else addition = ItemStack();
    repairItemCountCost_ = 0;
    data_[0] = 0;
    updating_ = false;
    anvilNameSet_ = false;
    anvilName_.clear();
}

bool RemoteMenu::stationAccepts(int slot, const ItemStack& stack) const {
    if (stack.isEmpty()) return false;
    if (kind_ == RemoteMenuKind::Cartography) {  // CartographyTableMenu's slots: a filled map; paper, an empty map or a glass pane
        const std::string& n = stack.type().name;
        return slot == 0 ? isFilledMapItem(n) : n == "paper" || n == "map" || n == "glass_pane";
    }
    if (kind_ == RemoteMenuKind::Loom) {  // LoomMenu's slots: a banner, a dye, a banner pattern
        const std::string& n = stack.type().name;
        return slot == 0 ? n.ends_with("_banner") : slot == 1 ? n.ends_with("_dye") : n.ends_with("_banner_pattern");
    }
    if (kind_ == RemoteMenuKind::Grindstone) return stack.isDamageable() || hasEnchantments(stack);  // GrindstoneMenu's input slots
    if (stationRecipes_) {
        const auto set = stationRecipes_->accepts.find(slot == 0 ? "smithing_template" : slot == 1 ? "smithing_base" : "smithing_addition");
        if (set != stationRecipes_->accepts.end()) return set->second.count(stack.item) != 0;
    }
    const auto recipes = currentRecipeManager();  // SmithingMenu: what some recipe takes in that place
    if (!recipes) return false;
    for (const SmithingRecipe& r : recipes->smithing()) {
        if ((slot == 0 ? r.templ : slot == 1 ? r.base : r.addition).test(stack.item)) return true;
    }
    return false;
}

// GrindstoneMenu.computeResult and SmithingMenu.createResult.
void RemoteMenu::updateStation() {
    if (ofServer_) return;  // (the result comes as a slot of its own)
    ItemStack result;
    if (kind_ == RemoteMenuKind::Grindstone) {
        const ItemStack& a = stationIn_.item(0);
        const ItemStack& b = stationIn_.item(1);
        const auto strip = [](ItemStack s) {  // GrindstoneMenu.removeNonCursesFrom: every enchantment but the curses goes, and the work done
            const bool book = s.type().name == "enchanted_book";
            std::vector<std::pair<std::string, int>> curses;
            for (const auto& [id, level] : enchantmentList(s, book)) {
                if (id.find("curse") != std::string::npos) curses.emplace_back(id, level);
            }
            s.components = editComponents(s.components, {"enchantments", "stored_enchantments", "repair_cost"});
            if (!curses.empty()) setEnchantments(s, curses, book);
            else if (book) {
                if (const auto plain = itemRegistry().find("book")) s.item = *plain;
            }
            return s;
        };
        if ((!a.isEmpty() || !b.isEmpty()) && (a.isEmpty() || a.count <= 1) && (b.isEmpty() || b.count <= 1)) {
            if (a.isEmpty() || b.isEmpty()) {
                const ItemStack& one = a.isEmpty() ? b : a;
                if (hasEnchantments(one)) result = strip(one);
            } else if (a.item == b.item) {  // mergeItems: the durability left of both, and 5 % more
                if (a.isDamageable()) {
                    const int max = a.maxDamage();
                    const int left = (max - a.damage) + (max - b.damage) + max * 5 / 100;
                    result = strip(a.copyWithCount(1));
                    result.damage = std::max(max - left, 0);
                } else if (a.maxStackSize() >= 2 && a.components == b.components) {
                    result = strip(a.copyWithCount(2));
                }
            }
        }
    } else if (const auto recipes = currentRecipeManager()) {
        const ItemStack& t = stationIn_.item(0);
        const ItemStack& base = stationIn_.item(1);
        const ItemStack& add = stationIn_.item(2);
        for (const SmithingRecipe& r : recipes->smithing()) {
            if (t.isEmpty() || base.isEmpty() || add.isEmpty() || !r.templ.test(t.item) || !r.base.test(base.item) || !r.addition.test(add.item)) continue;
            if (r.result != Item::Air) {  // transmuteCopy: the base's damage, name and components on the new item
                result = base.copyWithCount(1);
                result.item = r.result;
            } else {
                std::string material = add.type().trimMaterial;
                for (const auto& [name, entry] : componentEntries(add.components)) {  // (a data pack's material: the stack's own component)
                    if (name != "provides_trim_material" && name != "minecraft:provides_trim_material") continue;
                    const std::size_t open = entry.find_first_of("\"'"), close = open == std::string::npos ? open : entry.find(entry[open], open + 1);
                    if (close != std::string::npos) material = entry.substr(open + 1, close - open - 1);
                }
                if (material.starts_with("minecraft:")) material.erase(0, 10);
                if (material.empty()) continue;
                const auto id = [](const std::string& name) { return name.find(':') == std::string::npos ? "minecraft:" + name : name; };
                const std::string trim = "{material:\"" + id(material) + "\",pattern:\"" + id(r.pattern) + "\"}";
                bool same = false;
                for (const auto& [name, entry] : componentEntries(base.components)) same = same || (name == "trim" && entry.find(trim) != std::string::npos);
                if (same) continue;  // SmithingTrimRecipe.applyTrim: the same trim again makes nothing
                result = base.copyWithCount(1);
                result.components = editComponents(base.components, {}, "trim", trim);
            }
            smithed_ = r.id;
            break;
        }
    }
    resultSlots_.item(0) = std::move(result);
}

bool RemoteMenu::stationError() const {
    const int result = containerSlots_ - 1;
    if (slot(result).hasItem()) return false;
    if (kind_ == RemoteMenuKind::Grindstone) return slot(0).hasItem() || slot(1).hasItem();
    return slot(0).hasItem() && slot(1).hasItem() && slot(2).hasItem();
}

// The result was taken: a grindstone's inputs are emptied, a smithing table's each give one; then the result is worked out again.
void RemoteMenu::stationTaken() {
    if (kind_ == RemoteMenuKind::Cartography) {  // (the session keeps the new map first, then one of each input goes)
        if (onOutputTaken) onOutputTaken();
        for (int i = 0; i < 2; ++i) {
            stationIn_.item(i).shrink(1);
            if (stationIn_.item(i).count <= 0) stationIn_.item(i) = ItemStack();
        }
        slotsChanged();
        return;
    }
    if (kind_ == RemoteMenuKind::Loom) {  // LoomMenu's result slot: one banner and one dye go (the pattern item stays)
        for (int i = 0; i < 2; ++i) {
            stationIn_.item(i).shrink(1);
            if (stationIn_.item(i).count <= 0) stationIn_.item(i) = ItemStack();
        }
        if (stationIn_.item(0).isEmpty() || stationIn_.item(1).isEmpty()) selectedPattern_ = -1;
        updateLoom();
        if (onOutputTaken) onOutputTaken();
        return;
    }
    const auto enchantments = kind_ == RemoteMenuKind::Grindstone ? currentEnchantments() : nullptr;
    groundOff_ = enchantments ? grindstoneWorth(*enchantments, stationIn_.item(0)) + grindstoneWorth(*enchantments, stationIn_.item(1)) : 0;
    for (int i = 0; i < stationIn_.size(); ++i) {
        ItemStack& s = stationIn_.item(i);
        if (kind_ == RemoteMenuKind::Grindstone) s = ItemStack();
        else s.shrink(1);
        if (s.count <= 0) s = ItemStack();
    }
    updateStation();
    if (onOutputTaken) onOutputTaken();
}

// LoomMenu.slotsChanged: with a banner and a dye in, the buttons are the pattern slot's patterns; the chosen one stays chosen if it is still
// offered (the only one is chosen by itself); a banner with six layers takes no more.
void RemoteMenu::updateLoom() {
    const ItemStack& banner = stationIn_.item(0);
    const ItemStack& dye = stationIn_.item(1);
    if (banner.isEmpty() || dye.isEmpty()) {
        resultSlots_.item(0) = ItemStack();
        loomPatterns_.clear();
        selectedPattern_ = -1;
        return;
    }
    const std::vector<std::string> before = std::move(loomPatterns_);
    loomPatterns_ = loomPatternsFor ? loomPatternsFor(stationIn_.item(2)) : std::vector<std::string>{};
    std::string chosen;
    if (loomPatterns_.size() == 1) {
        selectedPattern_ = 0;
        chosen = loomPatterns_[0];
    } else if (selectedPattern_ >= 0 && selectedPattern_ < static_cast<int>(before.size())) {
        const auto it = std::find(loomPatterns_.begin(), loomPatterns_.end(), before[static_cast<std::size_t>(selectedPattern_)]);
        selectedPattern_ = it == loomPatterns_.end() ? -1 : static_cast<int>(it - loomPatterns_.begin());
        if (selectedPattern_ >= 0) chosen = *it;
    } else {
        selectedPattern_ = -1;
    }
    if (!chosen.empty() && loomFull()) {
        selectedPattern_ = -1;
        chosen.clear();
    }
    setupLoomResult(chosen);
}

bool RemoteMenu::loomFull() const { return bannerPatterns(const_cast<SimpleContainer&>(stationIn_).item(0)).size() >= 6; }

// LoomMenu.setupResultSlot: one of the banner with the pattern in the dye's colour on top.
void RemoteMenu::setupLoomResult(const std::string& pattern) {
    if (ofServer_) return;
    if (pattern.empty() || stationIn_.item(0).isEmpty() || stationIn_.item(1).isEmpty()) {
        resultSlots_.item(0) = ItemStack();
        return;
    }
    ItemStack result = stationIn_.item(0);
    result.count = 1;
    auto layers = bannerPatterns(result);
    const std::string& dye = stationIn_.item(1).type().name;
    layers.emplace_back(pattern, dye.substr(0, dye.size() - 4));
    setBannerPatterns(result, layers);
    resultSlots_.item(0) = std::move(result);
}

bool RemoteMenu::selectPattern(int index) {
    if (index < 0 || index >= static_cast<int>(loomPatterns_.size())) return false;
    selectedPattern_ = index;
    setupLoomResult(loomPatterns_[static_cast<std::size_t>(index)]);
    return true;
}

// StonecutterMenu.slotsChanged / setupRecipeList: a different item in the input makes a new list, with nothing chosen.
void RemoteMenu::updateCuts() {
    const ItemStack& in = cutInput_.item(0);
    const Item now = in.isEmpty() ? Item::Air : in.item;
    if (now == cutFor_) return;
    cutFor_ = now;
    selectedCut_ = -1;
    resultSlots_.item(0) = ItemStack();
    cuts_.clear();
    cutRecipes_ = currentRecipeManager();
    if (now != Item::Air) cuts_ = cutsOf(now);
}

std::vector<const CookingRecipe*> RemoteMenu::cutsOf(Item item) const {
    std::vector<const CookingRecipe*> out;
    if (!stationRecipes_ && !cutRecipes_) return out;
    for (const CookingRecipe& r : stationRecipes_ ? stationRecipes_->cuts : cutRecipes_->cooking()) {
        if (r.kind == CookingKind::Stonecutting && r.ingredient.test(item)) out.push_back(&r);
    }
    return out;
}

void RemoteMenu::setupCutResult() {
    if (ofServer_) return;
    const bool ok = selectedCut_ >= 0 && selectedCut_ < static_cast<int>(cuts_.size()) && !cutInput_.item(0).isEmpty();
    resultSlots_.item(0) = ok ? cuts_[static_cast<std::size_t>(selectedCut_)]->result : ItemStack();
}

bool RemoteMenu::selectCut(int index) {
    if (index < 0 || index >= static_cast<int>(cuts_.size())) return false;
    selectedCut_ = index;
    setupCutResult();
    return true;
}

void RemoteMenu::cutTaken() {
    (void)cutInput_.removeItem(0, 1);  // (an emptied input clears the list through slotsChanged)
    setupCutResult();
    if (onOutputTaken) onOutputTaken();
}

// CraftingMenu.removed: what is left in the grid goes back to the player.
void RemoteMenu::removed() {
    ContainerMenu::removed();
    if (ofServer_) return;  // (what is left in it comes back with the server's word about the inventory)
    if (localEnchanting_) {  // EnchantmentMenu.removed: the item and the lapis go back
        owned_.onChanged = nullptr;
        for (int i = 0; i < 2; ++i) {
            if (!owned_.item(i).isEmpty()) {
                ItemStack back = owned_.item(i);
                owned_.item(i) = ItemStack();
                if (!player_.inventory->add(back)) player_.drop(back);
            }
        }
        return;
    }
    if (localAnvil_) {  // ItemCombinerMenu.removed: the inputs go back to the player
        owned_.onChanged = nullptr;
        owned_.item(2) = ItemStack();
        for (int i = 0; i < 2; ++i) {
            if (!owned_.item(i).isEmpty()) {
                ItemStack back = owned_.item(i);
                owned_.item(i) = ItemStack();
                if (!player_.inventory->add(back)) player_.drop(back);
            }
        }
        return;
    }
    if (kind_ == RemoteMenuKind::Grindstone || kind_ == RemoteMenuKind::Smithing || kind_ == RemoteMenuKind::Loom || kind_ == RemoteMenuKind::Cartography) {  // the inputs go back
        resultSlots_.clearContent();
        stationIn_.onChanged = nullptr;
        clearContainer(stationIn_);
        return;
    }
    if (localBeacon_) {  // BeaconMenu.removed: the payment goes back
        clearContainer(owned_);
        return;
    }
    if (kind_ == RemoteMenuKind::Stonecutter) {  // StonecutterMenu.removed: the input goes back to the player
        resultSlots_.clearContent();
        cutInput_.onChanged = nullptr;
        clearContainer(cutInput_);
        return;
    }
    if (!localCrafting_) return;
    resultSlots_.clearContent();
    craftSlots_.onChanged = nullptr;  // (putting the grid back away must not work out recipes)
    clearContainer(craftSlots_);
    craftSlots_.onChanged = [this] { slotsChanged(); };
}

int RemoteMenu::imageHeight() const {
    switch (kind_) {
        case RemoteMenuKind::Chest: return 114 + rows_ * 18;
        case RemoteMenuKind::Shulker: return 167;
        case RemoteMenuKind::Hopper: return 133;
        case RemoteMenuKind::Beacon: return 219;
        default: return 166;
    }
}

int RemoteMenu::setFromServer(int menuSlot, ItemStack stack) {
    if (menuSlot < 0 || menuSlot >= slotCount()) return -1;
    Slot& s = *slots_[static_cast<std::size_t>(menuSlot)];
    const bool players = menuSlot >= containerSlots_;
    s.set(std::move(stack));
    return players ? s.slot : -1;
}

// AbstractContainerMenu.quickMoveStack in its plain form: from the container into the inventory (the end first), from the inventory into the container (a furnace takes the input
// and the fuel, a crafting table its grid, never the result). The server does the same and says what it really came to.
// CraftingMenu.quickMoveStack and AbstractFurnaceMenu.quickMoveStack, for the menus this game runs itself.
ItemStack RemoteMenu::quickMoveLocal(int index) {
    ItemStack original;
    Slot& slot = *slots_[static_cast<std::size_t>(index)];
    if (!slot.hasItem()) return original;
    ItemStack& stack = slot.getItem();
    original = stack;
    if (kind_ == RemoteMenuKind::BrewingStand) {  // BrewingStandMenu.quickMoveStack
        if (index >= 5) {
            if (isBrewingFuel(stack)) {
                if (!moveItemStackTo(stack, 4, 5, false) && !(isBrewingIngredient(stack) && moveItemStackTo(stack, 3, 4, false))) return ItemStack();
            } else if (isBrewingIngredient(stack)) {
                if (!moveItemStackTo(stack, 3, 4, false)) return ItemStack();
            } else if (isBrewingContainer(stack)) {
                if (!moveItemStackTo(stack, 0, 3, false)) return ItemStack();
            } else if (index < 32) {
                if (!moveItemStackTo(stack, 32, 41, false)) return ItemStack();
            } else if (!moveItemStackTo(stack, 5, 32, false)) {
                return ItemStack();
            }
        } else {
            if (!moveItemStackTo(stack, 5, 41, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        }
        if (stack.isEmpty()) slot.setByPlayer(ItemStack());
        else slot.setChanged();
        if (stack.count == original.count) return ItemStack();
        slot.onTake(player_, stack);
        return original;
    }
    if (kind_ == RemoteMenuKind::Grindstone || kind_ == RemoteMenuKind::Smithing || kind_ == RemoteMenuKind::Loom || kind_ == RemoteMenuKind::Cartography || localAnvil_) {  // GrindstoneMenu / ItemCombinerMenu / LoomMenu.quickMoveStack
        const int result = containerSlots_ - 1, inv = containerSlots_, hot = inv + 27, end = hot + 9;
        if (index == result) {
            if (!moveItemStackTo(stack, inv, end, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index < result) {
            if (!moveItemStackTo(stack, inv, end, false)) return ItemStack();
        } else {
            int target = -1;
            if (localAnvil_) {
                target = 0;  // (AnvilMenu takes anything in either input)
            } else if (kind_ == RemoteMenuKind::Grindstone) {
                if (stationIn_.item(0).isEmpty() || stationIn_.item(1).isEmpty()) target = 0;
            } else {
                for (int i = 0; i < 3 && target < 0; ++i) target = stationAccepts(i, stack) ? i : -1;
            }
            if (target >= 0) {
                if (!moveItemStackTo(stack, target, result, false)) return ItemStack();
            } else if (index < hot) {
                if (!moveItemStackTo(stack, hot, end, false)) return ItemStack();
            } else if (!moveItemStackTo(stack, inv, hot, false)) {
                return ItemStack();
            }
        }
        if (stack.isEmpty()) slot.setByPlayer(ItemStack());
        slot.setChanged();
        if (stack.count == original.count) return ItemStack();
        slot.onTake(player_, stack);
        return original;
    }
    if (kind_ == RemoteMenuKind::Stonecutter) {  // StonecutterMenu.quickMoveStack
        if (!cutRecipes_) cutRecipes_ = currentRecipeManager();
        if (index == 1) {
            if (!moveItemStackTo(stack, 2, 38, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index == 0) {
            if (!moveItemStackTo(stack, 2, 38, false)) return ItemStack();
        } else if (!cutsOf(stack.item).empty()) {
            if (!moveItemStackTo(stack, 0, 1, false)) return ItemStack();
        } else if (index < 29) {
            if (!moveItemStackTo(stack, 29, 38, false)) return ItemStack();
        } else if (!moveItemStackTo(stack, 2, 29, false)) {
            return ItemStack();
        }
        if (stack.isEmpty()) slot.setByPlayer(ItemStack());
        slot.setChanged();
        if (stack.count == original.count) return ItemStack();
        const ItemStack left = stack;  // (taking the result makes it again in the same slot, where `stack` points)
        slot.onTake(player_, stack);
        if (index == 1) player_.drop(left);
        return original;
    }
    if (localCrafting_) {
        if (index == 0) {
            if (!moveItemStackTo(stack, 10, 46, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index >= 10 && index < 46) {
            if (!moveItemStackTo(stack, 1, 10, false)) {
                if (index < 37) {
                    if (!moveItemStackTo(stack, 37, 46, false)) return ItemStack();
                } else if (!moveItemStackTo(stack, 10, 37, false)) {
                    return ItemStack();
                }
            }
        } else if (!moveItemStackTo(stack, 10, 46, false)) {
            return ItemStack();
        }
    } else {  // a furnace
        if (index == 2) {
            if (!moveItemStackTo(stack, 3, 39, true)) return ItemStack();
            slot.onQuickCraft(stack, original);
        } else if (index > 2) {
            if (canSmelt && canSmelt(stack)) {
                if (!moveItemStackTo(stack, 0, 1, false)) return ItemStack();
            } else if (isFuel && isFuel(stack)) {
                if (!moveItemStackTo(stack, 1, 2, false)) return ItemStack();
            } else if (index < 30) {
                if (!moveItemStackTo(stack, 30, 39, false)) return ItemStack();
            } else if (!moveItemStackTo(stack, 3, 30, false)) {
                return ItemStack();
            }
        } else if (!moveItemStackTo(stack, 3, 39, false)) {
            return ItemStack();
        }
    }
    if (stack.isEmpty()) slot.setByPlayer(ItemStack());
    else slot.setChanged();
    if (stack.count == original.count) return ItemStack();
    const ItemStack left = stack;  // (the grid used up makes a new result in the same slot, where `stack` points)
    slot.onTake(player_, stack);
    if (index == 0 && localCrafting_) player_.drop(left);
    return original;
}

ItemStack RemoteMenu::quickMoveStack(int index) {
    ItemStack original;
    if (index < 0 || index >= slotCount()) return original;
    const bool furnaceKind = kind_ == RemoteMenuKind::Furnace || kind_ == RemoteMenuKind::BlastFurnace || kind_ == RemoteMenuKind::Smoker;
    if (localEnchanting_) {  // EnchantmentMenu.quickMoveStack
        Slot& slot = *slots_[static_cast<std::size_t>(index)];
        if (!slot.hasItem()) return ItemStack();
        ItemStack& stack = slot.getItem();
        const ItemStack original = stack;
        if (index < 2) {
            if (!moveItemStackTo(stack, 2, 38, true)) return ItemStack();
        } else if (stack.type().name == "lapis_lazuli") {
            if (!moveItemStackTo(stack, 1, 2, true)) return ItemStack();
        } else {
            if (slots_[0]->hasItem() || !slots_[0]->mayPlace(stack)) return ItemStack();
            slots_[0]->setByPlayer(stack.copyWithCount(1));
            stack.shrink(1);
        }
        if (stack.isEmpty()) slot.setByPlayer(ItemStack());
        else slot.setChanged();
        if (stack.count == original.count) return ItemStack();
        slot.onTake(player_, stack);
        return original;
    }
    if (kind_ == RemoteMenuKind::Crafter) {  // CrafterMenu.quickMoveStack: the grid's open slots and the inventory trade; the preview gives nothing
        Slot& from = *slots_[static_cast<std::size_t>(index)];
        const int preview = slotCount() - 1;
        if (index == preview || !from.hasItem()) return original;
        ItemStack& moving = from.getItem();
        original = moving;
        const bool fromGrid = index < 9;
        if (!moveItemStackTo(moving, fromGrid ? 9 : 0, fromGrid ? preview : 9, fromGrid)) return ItemStack();
        if (moving.isEmpty()) from.set(ItemStack());
        else from.setChanged();
        return original;
    }
    if (localCrafting_ || localAnvil_ || kind_ == RemoteMenuKind::BrewingStand || kind_ == RemoteMenuKind::Stonecutter || kind_ == RemoteMenuKind::Grindstone || kind_ == RemoteMenuKind::Smithing || kind_ == RemoteMenuKind::Loom || kind_ == RemoteMenuKind::Cartography || (furnaceKind && (isFuel || canSmelt))) return quickMoveLocal(index);
    Slot& slot = *slots_[static_cast<std::size_t>(index)];
    if (!slot.hasItem()) return original;
    ItemStack& stack = slot.getItem();
    original = stack;
    if (index < containerSlots_) {
        if (!moveItemStackTo(stack, containerSlots_, slotCount(), true)) return ItemStack();
    } else {
        int from = 0, to = containerSlots_;
        if (kind_ == RemoteMenuKind::Furnace || kind_ == RemoteMenuKind::BlastFurnace || kind_ == RemoteMenuKind::Smoker) to = 2;
        if (kind_ == RemoteMenuKind::Crafting) from = 1;
        if (!moveItemStackTo(stack, from, to, false)) return ItemStack();
    }
    if (stack.isEmpty()) slot.set(ItemStack());
    else slot.setChanged();
    if (kind_ == RemoteMenuKind::Merchant && index == 2 && onOutputTaken) {  // (MerchantResultSlot: a trade made)
        quickTaking = true;
        slot.onTake(player_, original);
        quickTaking = false;
    }
    return original;
}

}  // namespace falcon
