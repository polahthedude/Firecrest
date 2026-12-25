#include "falcon/world/block_containers.hpp"
#include "falcon/world/attributes.hpp"
#include "falcon/world/maps.hpp"
#include <fstream>
#include <set>
#include "falcon/world/brewing.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/world/day_cycle.hpp"
#include "falcon/world/mob.hpp"
// D:/Projects/Falcon/tests/items tests: menus.
#include "test_items_support.hpp"

void test_item_stack_rules() {
    ItemStack stone = S("stone", 10);
    CHECK(!stone.isEmpty() && stone.maxStackSize() == 64 && stone.isStackable());
    ItemStack taken = stone.split(4);
    CHECK(taken.count == 4 && stone.count == 6 && taken.item == stone.item);
    ItemStack all = stone.split(100);  // more than there is: everything
    CHECK(all.count == 6 && stone.isEmpty());
    CHECK(ItemStack().isEmpty() && S("stone", 0).isEmpty() && !S("stone", 1).isEmpty());
    CHECK(S("apple", 3).copyWithCount(7).count == 7 && ItemStack().copyWithCount(5).isEmpty());

    ItemStack pick = S("diamond_pickaxe");
    CHECK(pick.maxStackSize() == 1 && pick.isDamageable() && !pick.isDamaged() && !pick.isStackable());
    CHECK(pick.barWidth() == 13);
    pick.damage = 1;
    CHECK(pick.isDamaged() && pick.barWidth() == 13 && pick.maxDamage() == 1561);
    pick.damage = 780;
    CHECK(pick.barWidth() == 7);  // round(13 - 780 * 13 / 1561) = round(6.5) = 7
    pick.damage = 1561;
    CHECK(pick.barWidth() == 0 && pick.barColor() == 0xFF0000);
    ItemStack fresh = S("diamond_pickaxe");
    CHECK(fresh.barColor() == 0x00FF00);

    // Like items stack only when the components match.
    ItemStack a = S("stone", 1), b = S("stone", 5);
    CHECK(isSameItemSameComponents(a, b) && isSameItem(a, b));
    b.customName = "Rock";
    CHECK(!isSameItemSameComponents(a, b) && isSameItem(a, b));
    CHECK(!isSameItemSameComponents(S("stone"), S("dirt")));
    CHECK(isSameItemSameComponents(ItemStack(), ItemStack()));
    ItemStack worn = S("diamond_pickaxe");
    worn.damage = 5;
    CHECK(!isSameItemSameComponents(worn, S("diamond_pickaxe")));
}

void test_inventory_add() {
    Inventory inv;
    ItemStack s = S("stone", 70);
    CHECK(inv.add(s) && s.isEmpty());
    CHECK(describe(inv.item(0)) == "stonex64" && describe(inv.item(1)) == "stonex6");
    ItemStack more = S("stone", 60);
    CHECK(inv.add(more) && more.isEmpty());
    CHECK(describe(inv.item(1)) == "stonex64" && describe(inv.item(2)) == "stonex2");

    // The held slot is looked at first, then the offhand.
    Inventory held;
    held.item(4) = S("apple", 10);
    held.item(2) = S("apple", 10);
    held.selected = 4;
    ItemStack apple = S("apple", 5);
    CHECK(held.add(apple) && held.item(4).count == 15 && held.item(2).count == 10);
    held.offhand() = S("stone", 3);
    ItemStack stone = S("stone", 2);
    held.item(0) = S("stone", 9);
    held.selected = 7;
    CHECK(held.add(stone) && held.offhand().count == 5 && held.item(0).count == 9);

    // A full inventory takes nothing; what does not fit stays in the stack.
    Inventory full;
    for (int i = 0; i < Inventory::kMainSize; ++i) full.item(i) = S("dirt", 64);
    ItemStack rock = S("stone", 4);
    CHECK(!full.add(rock) && rock.count == 4);
    full.item(20) = S("stone", 62);
    full.add(rock);  // (like the game's, the return value only tells about the last round: 2 went in, 2 are left)
    CHECK(rock.count == 2 && full.item(20).count == 64);
    // Creative: always succeeds.
    Inventory creative;
    creative.infiniteMaterials = true;
    for (int i = 0; i < Inventory::kMainSize; ++i) creative.item(i) = S("dirt", 64);
    ItemStack gift = S("stone", 4);
    CHECK(creative.add(gift) && gift.isEmpty());

    // A worn tool needs a slot of its own and is never merged.
    Inventory tools;
    ItemStack pick = S("diamond_pickaxe");
    pick.damage = 10;
    CHECK(tools.add(pick) && pick.isEmpty() && tools.item(0).damage == 10);
    ItemStack pick2 = S("diamond_pickaxe");
    CHECK(tools.add(pick2) && tools.item(1).type().name == "diamond_pickaxe");

    // Pick block: findSlotMatching, suitable hotbar slot, pickSlot, addAndPick.
    Inventory p;
    p.item(20) = S("cobblestone", 7);
    p.selected = 3;
    CHECK(p.findSlotMatching(S("cobblestone")) == 20 && p.findSlotMatching(S("dirt")) == -1);
    p.item(3) = S("dirt", 2);
    p.pickSlot(20);  // the held slot is occupied, so the next empty hotbar slot (4) gets it
    CHECK(p.selected == 4 && describe(p.item(4)) == "cobblestonex7" && p.item(20).isEmpty() && describe(p.item(3)) == "dirtx2");
    Inventory q;
    q.selected = 2;
    for (int i = 0; i < 9; ++i) q.item(i) = S("dirt", i + 1);
    q.addAndPick(S("stone"));  // no empty hotbar slot: the held one is replaced and its stack moves out of the hotbar
    CHECK(q.selected == 2 && q.item(2).type().name == "stone" && q.item(9).type().name == "dirt" && q.item(9).count == 3);
    Inventory r;
    r.selected = 5;
    r.item(5) = S("sand", 4);
    r.addAndPick(S("stone"));
    CHECK(r.selected == 6 && r.item(6).type().name == "stone" && r.item(5).count == 4);

    // Q drops one, Ctrl+Q the stack.
    Inventory d;
    d.item(0) = S("stone", 5);
    ItemStack one = d.removeFromSelected(false);
    CHECK(one.count == 1 && d.item(0).count == 4);
    ItemStack rest = d.removeFromSelected(true);
    CHECK(rest.count == 4 && d.item(0).isEmpty() && d.removeFromSelected(true).isEmpty());
}

// ---------------------------------------------------------------------------------------------------------------
// Menu clicks

// What a server is told of a click: the slot, the slots that changed with what they hold now, and the cursor; and that the menu was closed.
void test_menu_click_hook() {
    Rig r;
    r.put(kHot, S("stone", 20));
    int calls = 0, slot = -2;
    std::vector<std::pair<int, ItemStack>> changed;
    ItemStack carried;
    r.menu->onClicked = [&](int s, int, ClickType, const std::vector<std::pair<int, ItemStack>>& c, const ItemStack& cursor) {
        ++calls;
        slot = s;
        changed = c;
        carried = cursor;
    };
    r.click(kHot);  // picked up: the slot is empty and the cursor holds the stack
    CHECK(calls == 1 && slot == kHot);
    CHECK(changed.size() == 1 && changed[0].first == kHot && changed[0].second.isEmpty());
    CHECK(carried.count == 20);
    r.click(10);  // put down in another slot
    CHECK(calls == 2 && slot == 10);
    CHECK(changed.size() == 1 && changed[0].first == 10 && changed[0].second.count == 20);
    CHECK(carried.isEmpty());
    r.click(10, 1, ClickType::Pickup);
    CHECK(calls == 3);
    int closed = 0;
    r.menu->onRemoved = [&] { ++closed; };
    r.menu->removed();
    CHECK(closed == 1);
}

// The window of a container a server opened: its slots then the player's, the kinds that can be shown, clicks played out by the menu's rules and told on, a shift-click that
// goes the right way, and what the server says about a slot.
// What items add to attributes: their own list (in place of the item's defaults), by the slot they are in, amounts then shares; one id once.
void test_attribute_bonuses() {
    const Item stone = *itemRegistry().find("stone");
    ItemStack boots(stone, 1), legs(stone, 1), none;
    boots.components = R"([attribute_modifiers=[{type:"minecraft:movement_speed",amount:0.5,operation:"add_multiplied_total",slot:"feet",id:"a"},)"
                       R"({type:"max_health",amount:10.0,operation:"add_value",slot:"armor",id:"b"},{type:"max_health",amount:6.0,slot:"mainhand",id:"c"}]])";
    legs.components = R"([attribute_modifiers=[{type:"max_health",amount:10.0,slot:"legs",id:"b"},{type:"knockback_resistance",amount:0.5,slot:"any",id:"d"}]])";
    CHECK(hasOwnModifiers(boots) && ownModifiers(boots).size() == 3 && !hasOwnModifiers(ItemStack(stone, 1)));
    AttributeBonuses bonuses;
    bonuses.update({&none, &none, &boots, &legs, &none, &none});
    CHECK(bonuses.apply(Attribute::MaxHealth, 20.0) == 30.0);  // (one "b", and the main hand's "c" does not count on the feet)
    CHECK(std::abs(bonuses.apply(Attribute::MovementSpeed, 0.1) - 0.15) < 1e-9);
    CHECK(bonuses.apply(Attribute::KnockbackResistance, 0.0) == 0.5);
    bonuses.update({&boots, &none, &none, &none, &none, &none});
    CHECK(bonuses.apply(Attribute::MaxHealth, 20.0) == 26.0 && bonuses.apply(Attribute::MovementSpeed, 0.1) == 0.1);
    bonuses.update({&none, &none, &none, &none, &none, &none});
    CHECK(bonuses.apply(Attribute::MaxHealth, 20.0) == 20.0);
}

// What is made is told as it is taken out of a result slot (for the statistics): lifted with the cursor or shift-clicked, each once.
void test_crafted_count() {
    Inventory inventory;
    MenuPlayer player;
    player.inventory = &inventory;
    int made = 0;
    player.crafted = [&made](const ItemStack&, int count) { made += count; };
    const Item stone = *itemRegistry().find("stone");
    RemoteMenu furnace(player, RemoteMenuKind::Furnace, 0, 8);
    furnace.isFuel = [](const ItemStack&) { return false; };
    furnace.setFromServer(2, ItemStack(stone, 4));
    furnace.clicked(2, 0, ClickType::Pickup);
    CHECK(made == 4);
    furnace.setFromServer(2, ItemStack(stone, 3));
    furnace.clicked(2, 0, ClickType::QuickMove);
    CHECK(made == 7);
}

void test_remote_menu() {
    RemoteMenuKind kind;
    int rows = 0;
    CHECK(remoteMenuKindOf("generic_9x3", kind, rows) && kind == RemoteMenuKind::Chest && rows == 3);
    CHECK(remoteMenuKindOf("generic_9x6", kind, rows) && rows == 6);
    CHECK(remoteMenuKindOf("furnace", kind, rows) && kind == RemoteMenuKind::Furnace);
    CHECK(remoteMenuKindOf("hopper", kind, rows) && kind == RemoteMenuKind::Hopper);
    CHECK(remoteMenuKindOf("beacon", kind, rows) && kind == RemoteMenuKind::Beacon);
    CHECK(!remoteMenuKindOf("generic_9x7", kind, rows) && !remoteMenuKindOf("", kind, rows));

    Inventory inventory;
    MenuPlayer player;
    player.inventory = &inventory;
    RemoteMenu chest(player, RemoteMenuKind::Chest, 3, 7);
    CHECK(chest.containerId() == 7 && chest.containerSlots() == 27 && chest.slotCount() == 27 + 36 && chest.imageHeight() == 168);
    CHECK(chest.slot(0).x == 8 && chest.slot(0).y == 18 && chest.slot(26).x == 8 + 8 * 18 && chest.slot(26).y == 18 + 2 * 18);
    CHECK(chest.slot(27).y == 85 && chest.slot(27 + 27).y == 85 + 58);  // the inventory's first row, and the hotbar 58 below it
    // the server fills a slot of the container and one of the player's (menu slot 27 is the inventory's slot 9; 54 the hotbar's first)
    const Item stone = *itemRegistry().find("stone");
    CHECK(chest.setFromServer(3, ItemStack(stone, 5)) == -1);
    CHECK(chest.setFromServer(27, ItemStack(stone, 2)) == 9);
    CHECK(chest.setFromServer(54, ItemStack(stone, 3)) == 0);
    CHECK(inventory.item(9).count == 2 && inventory.item(0).count == 3);
    int told = 0;
    std::vector<std::pair<int, ItemStack>> changed;
    chest.onClicked = [&](int, int, ClickType, const std::vector<std::pair<int, ItemStack>>& c, const ItemStack&) {
        ++told;
        changed = c;
    };
    chest.clicked(3, 0, ClickType::Pickup);  // pick the stack up
    CHECK(told == 1 && chest.carried().count == 5 && !chest.slot(3).hasItem());
    CHECK(changed.size() == 1 && changed[0].first == 3);
    chest.clicked(4, 0, ClickType::Pickup);  // put it down in the next slot
    CHECK(chest.slot(4).getItem().count == 5 && chest.carried().isEmpty());
    chest.clicked(4, 0, ClickType::QuickMove);  // shift-click: into the inventory; the stack of the same item (hotbar slot 0, 3 of them) is joined first
    CHECK(!chest.slot(4).hasItem() && inventory.item(0).count == 8);
    chest.clicked(54, 0, ClickType::QuickMove);  // from the inventory into the chest: no stack of it there, so the first empty slot
    CHECK(!inventory.item(0).count && chest.slot(0).getItem().count == 8);

    RemoteMenu furnace(player, RemoteMenuKind::Furnace, 0, 8);
    CHECK(furnace.containerSlots() == 3 && furnace.slotCount() == 3 + 36 && furnace.slot(2).x == 116 && furnace.slot(2).y == 35);
    furnace.setFromServer(2, ItemStack(stone, 4));
    CHECK(!furnace.slot(2).mayPlace(ItemStack(stone, 1)));  // nothing is put into the output
    furnace.setData(2, 90);
    CHECK(furnace.data(2) == 90 && furnace.data(7) == 0);
    {  // an anvil: the result can be taken only with the levels it costs; an enchanting table: the lapis slot takes lapis only and the other one thing
        CHECK(remoteMenuKindOf("anvil", kind, rows) && kind == RemoteMenuKind::Anvil && remoteMenuKindOf("enchantment", kind, rows) && kind == RemoteMenuKind::Enchanting);
        RemoteMenu anvil(player, RemoteMenuKind::Anvil, 0, 10);
        CHECK(anvil.containerSlots() == 3 && anvil.slot(0).x == 27 && anvil.slot(1).x == 76 && anvil.slot(2).x == 134 && anvil.slot(2).y == 47);
        int level = 3;
        anvil.experienceLevel = [&level] { return level; };
        anvil.setData(0, 5);
        CHECK(!anvil.slot(2).mayPickup(anvil.player()));  // three levels, five wanted
        level = 5;
        CHECK(anvil.slot(2).mayPickup(anvil.player()));
        anvil.setData(0, 0);
        CHECK(!anvil.slot(2).mayPickup(anvil.player()));  // nothing to take
        CHECK(!anvil.slot(2).mayPlace(ItemStack(stone, 1)));
        RemoteMenu enchanting(player, RemoteMenuKind::Enchanting, 0, 11);
        CHECK(enchanting.containerSlots() == 2 && enchanting.slot(0).x == 15 && enchanting.slot(1).x == 35 && enchanting.slot(0).maxStackSize() == 1);
        CHECK(!enchanting.slot(1).mayPlace(ItemStack(stone, 1)));
        const auto lapis = itemRegistry().find("lapis_lazuli");  // (the registry of these tests may be a small one that has no lapis)
        if (lapis) CHECK(enchanting.slot(1).mayPlace(ItemStack(*lapis, 3)));
        enchanting.setData(9, 4);
        CHECK(enchanting.data(9) == 4 && enchanting.data(11) == 0);
    }
    RemoteMenu crafting(player, RemoteMenuKind::Crafting, 0, 9);
    CHECK(crafting.containerSlots() == 10 && crafting.slot(0).x == 124 && crafting.slot(1).x == 30 && crafting.slot(9).x == 30 + 2 * 18 && crafting.slot(9).y == 17 + 2 * 18);
    // A crafter: nine grid slots that can be switched off, the player's, and a preview nothing touches; shift-clicks and hoppers pass a switched-off
    // slot by, hoppers spread their items, and the comparator counts filled and switched-off slots.
    {
        inventory = Inventory();
        BlockStorage block(StorageKind::Dispenser);
        RemoteMenu crafter(player, RemoteMenuKind::Crafter, 0, 12, &block.items);
        CHECK(crafter.containerSlots() == 9 && crafter.slotCount() == 9 + 36 + 1 && crafter.slot(0).x == 26 && crafter.slot(8).y == 17 + 2 * 18 && crafter.slot(45).x == 134);
        crafter.onSlotSwitched = [&block](int slot, bool off) { block.disabledSlots = static_cast<std::uint16_t>(off ? block.disabledSlots | (1 << slot) : block.disabledSlots & ~(1 << slot)); };
        crafter.switchSlot(0, true);
        CHECK(block.disabledSlots == 1 && crafter.data(0) == 1 && !crafter.slot(0).mayPlace(ItemStack(stone, 1)) && crafterSignal(block) == 1);
        CHECK(!crafterTakes(block, 0, ItemStack(stone, 1)) && crafterTakes(block, 1, ItemStack(stone, 1)));
        CHECK(!crafter.slot(45).mayPlace(ItemStack(stone, 1)) && !crafter.slot(45).mayPickup(crafter.player()));
        inventory.item(0) = ItemStack(stone, 5);
        crafter.clicked(9 + 27, 0, ClickType::QuickMove);
        CHECK(!crafter.slot(0).hasItem() && crafter.slot(1).getItem().count == 5 && crafterSignal(block) == 2);
        crafter.switchSlot(1, true);  // (a filled slot stays on)
        CHECK(block.disabledSlots == 1);
        CHECK(!crafterTakes(block, 1, ItemStack(stone, 1)));  // (slot 2 is empty: it comes first)
        CHECK(crafterTakes(block, 2, ItemStack(stone, 1)));
        for (int i = 2; i < 9; ++i) block.items.item(i) = ItemStack(stone, 5);
        CHECK(crafterTakes(block, 1, ItemStack(stone, 1)) && crafterSignal(block) == 9);
        block.items.item(8).count = 4;
        CHECK(!crafterTakes(block, 1, ItemStack(stone, 1)) && crafterTakes(block, 8, ItemStack(stone, 1)));
        BlockStorages storages;
        storages.ensure({1, 2, 3}, StorageKind::Dispenser).disabledSlots = 5;
        BlockStorages loaded;
        loaded.fromNbt(storages.toNbt());
        CHECK(loaded.find({1, 2, 3}) != nullptr && loaded.find({1, 2, 3})->disabledSlots == 5);
        inventory = Inventory();
    }
}

void test_menu_pickup_and_place() {
    {  // left click picks up the whole stack, left click on an empty slot puts it all down
        Rig r;
        r.put(kHot, S("stone", 20));
        r.click(kHot);
        CHECK_CARRIED(r, "stonex20");
        CHECK_SLOT(r, kHot, "-");
        r.click(10);
        CHECK_CARRIED(r, "-");
        CHECK_SLOT(r, 10, "stonex20");
    }
    {  // right click picks up half, rounded up; right click on an empty slot puts one down
        Rig r;
        r.put(10, S("stone", 5));
        r.click(10, 1);
        CHECK_CARRIED(r, "stonex3");
        CHECK_SLOT(r, 10, "stonex2");
        r.click(11, 1);
        CHECK_CARRIED(r, "stonex2");
        CHECK_SLOT(r, 11, "stonex1");
        r.click(11, 1);  // onto the same item: one more
        CHECK_CARRIED(r, "stonex1");
        CHECK_SLOT(r, 11, "stonex2");
        r.click(11, 1);  // the last one
        CHECK_CARRIED(r, "-");
        CHECK_SLOT(r, 11, "stonex3");
    }
    {  // a single item right-clicked: all of it
        Rig r;
        r.put(10, S("stone", 1));
        r.click(10, 1);
        CHECK_CARRIED(r, "stonex1");
        CHECK_SLOT(r, 10, "-");
    }
    {  // left click onto the same item merges up to the stack limit
        Rig r;
        r.put(10, S("stone", 40));
        r.put(11, S("stone", 30));
        r.click(11);
        r.click(10);
        CHECK_SLOT(r, 10, "stonex64");
        CHECK_CARRIED(r, "stonex6");
    }
    {  // another item: the stacks swap
        Rig r;
        r.put(10, S("stone", 3));
        r.put(11, S("dirt", 4));
        r.click(10);
        r.click(11);
        CHECK_SLOT(r, 11, "stonex3");
        CHECK_CARRIED(r, "dirtx4");
    }
    {  // right click on another item does swap too (the carried stack fits)
        Rig r;
        r.put(10, S("stone", 3));
        r.put(11, S("dirt", 4));
        r.click(10);
        r.click(11, 1);
        CHECK_SLOT(r, 11, "stonex3");
        CHECK_CARRIED(r, "dirtx4");
    }
    {  // a tool (stack size 1) swaps and never merges
        Rig r;
        r.put(10, S("diamond_pickaxe"));
        r.put(11, S("diamond_pickaxe"));
        r.click(10);
        r.click(11);
        CHECK_SLOT(r, 11, "diamond_pickaxex1");
        CHECK_CARRIED(r, "diamond_pickaxex1");
    }
    {  // clicking an empty slot with nothing on the cursor does nothing
        Rig r;
        r.click(10);
        r.click(10, 1);
        CHECK_CARRIED(r, "-");
        CHECK_SLOT(r, 10, "-");
    }
    {  // a stack of 16 and the limit of 64: ender pearls stack to 16 only
        Rig r;
        r.put(10, S("ender_pearl", 16));
        r.put(11, S("ender_pearl", 10));
        r.click(11);
        r.click(10);
        CHECK_SLOT(r, 10, "ender_pearlx16");
        CHECK_CARRIED(r, "ender_pearlx10");
    }
}

void test_menu_armor_and_offhand() {
    {  // the helmet slot only takes helmets; the chestplate slot only chestplates
        Rig r;
        r.put(10, S("iron_chestplate"));
        r.click(10);
        r.click(5);  // helmet slot
        CHECK_SLOT(r, 5, "-");
        CHECK_CARRIED(r, "iron_chestplatex1");
        r.click(6);  // chest slot
        CHECK_SLOT(r, 6, "iron_chestplatex1");
        CHECK_CARRIED(r, "-");
        CHECK(r.inventory.item(Inventory::kChest).type().name == "iron_chestplate");
    }
    {  // the offhand takes anything, up to a full stack
        Rig r;
        r.put(10, S("stone", 30));
        r.click(10);
        r.click(kOff);
        CHECK_SLOT(r, kOff, "stonex30");
        CHECK(r.inventory.offhand().count == 30);
    }
    {  // shift-click: chestplate to the chest slot, a second one to the hotbar/inventory
        Rig r;
        r.put(9, S("iron_chestplate"));
        r.put(10, S("iron_chestplate"));
        r.click(9, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 9, "-");
        CHECK_SLOT(r, 6, "iron_chestplatex1");
        r.click(10, 0, ClickType::QuickMove);  // the slot is taken: main -> hotbar
        CHECK_SLOT(r, 6, "iron_chestplatex1");
        CHECK_SLOT(r, 10, "-");
        CHECK_SLOT(r, kHot, "iron_chestplatex1");
    }
    {  // shift-click on the worn armor: back into the inventory (the inventory slots first, 9 up)
        Rig r;
        r.put(8, S("iron_helmet"));  // wrong slot content for the test, but shift-click only looks at the index
        r.click(8, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 8, "-");
        CHECK_SLOT(r, 9, "iron_helmetx1");
    }
    {  // a shield goes to the offhand
        Rig r;
        r.put(kHot + 2, S("shield"));
        r.click(kHot + 2, 0, ClickType::QuickMove);
        CHECK_SLOT(r, kOff, "shieldx1");
        CHECK_SLOT(r, kHot + 2, "-");
    }
}

void test_menu_quick_move() {
    {  // hotbar -> main: the first free main slot, after merging onto stacks that have room
        Rig r;
        r.put(kHot, S("stone", 30));
        r.put(12, S("stone", 40));
        r.click(kHot, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 12, "stonex64");
        CHECK_SLOT(r, 9, "stonex6");
        CHECK_SLOT(r, kHot, "-");
    }
    {  // main -> hotbar
        Rig r;
        r.put(20, S("dirt", 5));
        r.put(kHot + 1, S("dirt", 60));
        r.click(20, 0, ClickType::QuickMove);
        CHECK_SLOT(r, kHot + 1, "dirtx64");
        CHECK_SLOT(r, kHot, "dirtx1");
        CHECK_SLOT(r, 20, "-");
    }
    {  // a full destination: the stack stays where it was
        Rig r;
        for (int i = 9; i < 36; ++i) r.put(i, S("dirt", 64));
        r.put(kHot, S("stone", 5));
        r.click(kHot, 0, ClickType::QuickMove);
        CHECK_SLOT(r, kHot, "stonex5");
    }
    {  // partly moved: the rest stays
        Rig r;
        for (int i = 9; i < 36; ++i) r.put(i, S("dirt", 64));
        r.put(10, S("stone", 40));  // the only slot with room for stone
        r.put(kHot, S("stone", 50));
        r.click(kHot, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 10, "stonex64");
        CHECK_SLOT(r, kHot, "stonex26");
    }
    {  // shift-click from a crafting grid slot goes to the inventory, from the main slots to the hotbar
        Rig r;
        r.put(1, S("oak_planks", 5));
        r.click(1, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 1, "-");
        CHECK_SLOT(r, 9, "oak_planksx5");
    }
}

void test_menu_swap_and_throw() {
    {  // a number key swaps a hovered slot with a hotbar slot
        Rig r;
        r.put(10, S("stone", 5));
        r.put(kHot + 2, S("dirt", 3));
        r.click(10, 2, ClickType::Swap);
        CHECK_SLOT(r, 10, "dirtx3");
        CHECK_SLOT(r, kHot + 2, "stonex5");
    }
    {  // into an empty hotbar slot, and from an empty slot
        Rig r;
        r.put(10, S("stone", 5));
        r.click(10, 0, ClickType::Swap);
        CHECK_SLOT(r, kHot, "stonex5");
        CHECK_SLOT(r, 10, "-");
        r.click(11, 0, ClickType::Swap);  // hovered slot empty: the hotbar stack moves in
        CHECK_SLOT(r, 11, "stonex5");
        CHECK_SLOT(r, kHot, "-");
    }
    {  // F: swap with the offhand
        Rig r;
        r.put(10, S("stone", 5));
        r.put(kOff, S("apple", 2));
        r.click(10, 40, ClickType::Swap);
        CHECK_SLOT(r, 10, "applex2");
        CHECK_SLOT(r, kOff, "stonex5");
    }
    {  // swapping with an armor slot only works when the item fits it
        Rig r;
        r.put(kHot, S("stone", 5));
        r.click(5, 0, ClickType::Swap);  // helmet slot refuses stone
        CHECK_SLOT(r, 5, "-");
        CHECK_SLOT(r, kHot, "stonex5");
        r.put(kHot, S("iron_helmet"));
        r.click(5, 0, ClickType::Swap);
        CHECK_SLOT(r, 5, "iron_helmetx1");
        CHECK_SLOT(r, kHot, "-");
        r.click(5, 0, ClickType::Swap);  // and back
        CHECK_SLOT(r, kHot, "iron_helmetx1");
    }
    {  // Q drops one, Ctrl+Q the whole stack
        Rig r;
        r.put(10, S("stone", 5));
        r.click(10, 0, ClickType::Throw);
        CHECK_SLOT(r, 10, "stonex4");
        CHECK(r.droppedCount("stone") == 1);
        r.click(10, 1, ClickType::Throw);
        CHECK_SLOT(r, 10, "-");
        CHECK(r.droppedCount("stone") == 5);
    }
    {  // a click outside the window: left drops the carried stack, right one at a time
        Rig r;
        r.put(10, S("stone", 3));
        r.click(10);
        r.click(kOutsideSlot, 1);
        CHECK_CARRIED(r, "stonex2");
        CHECK(r.droppedCount("stone") == 1);
        r.click(kOutsideSlot, 0);
        CHECK_CARRIED(r, "-");
        CHECK(r.droppedCount("stone") == 3);
    }
    {  // Q does nothing while a stack is on the cursor
        Rig r;
        r.put(10, S("stone", 3));
        r.put(11, S("dirt", 3));
        r.click(10);
        r.click(11, 0, ClickType::Throw);
        CHECK_SLOT(r, 11, "dirtx3");
        CHECK(r.dropped.empty());
    }
    {  // middle click: a full stack in creative only
        Rig c(true);
        c.put(10, S("stone", 1));
        c.click(10, 2, ClickType::Clone);
        CHECK_CARRIED(c, "stonex64");
        CHECK_SLOT(c, 10, "stonex1");
        Rig s(false);
        s.put(10, S("stone", 1));
        s.click(10, 2, ClickType::Clone);
        CHECK_CARRIED(s, "-");
    }
}

// A drag: header 0 (start) with the type, then header 1 for each slot passed over, then header 2 (end).
void drag(Rig& r, int type, const std::vector<int>& slots) {
    r.click(kOutsideSlot, ContainerMenu::getQuickcraftMask(0, type), ClickType::QuickCraft);
    for (int s : slots) r.click(s, ContainerMenu::getQuickcraftMask(1, type), ClickType::QuickCraft);
    r.click(kOutsideSlot, ContainerMenu::getQuickcraftMask(2, type), ClickType::QuickCraft);
}

void test_menu_drag() {
    {  // left drag spreads evenly, rounding down; the rest stays on the cursor
        Rig r;
        r.put(10, S("stone", 10));
        r.click(10);
        drag(r, 0, {11, 12, 13});
        CHECK_SLOT(r, 11, "stonex3");
        CHECK_SLOT(r, 12, "stonex3");
        CHECK_SLOT(r, 13, "stonex3");
        CHECK_CARRIED(r, "stonex1");
    }
    {  // right drag gives one to each
        Rig r;
        r.put(10, S("stone", 5));
        r.click(10);
        drag(r, 1, {11, 12, 13});
        CHECK_SLOT(r, 11, "stonex1");
        CHECK_SLOT(r, 13, "stonex1");
        CHECK_CARRIED(r, "stonex2");
    }
    {  // as many slots as items: one each, nothing left
        Rig r;
        r.put(10, S("stone", 3));
        r.click(10);
        drag(r, 0, {11, 12, 13});
        CHECK_SLOT(r, 11, "stonex1");
        CHECK_CARRIED(r, "-");
    }
    {  // a slot may only be joined while there are items left for it: 2 items, 4 slots -> the first two slots
        Rig r;
        r.put(10, S("stone", 2));
        r.click(10);
        drag(r, 0, {11, 12, 13, 14});
        CHECK_SLOT(r, 11, "stonex1");
        CHECK_SLOT(r, 12, "stonex1");
        CHECK_SLOT(r, 13, "-");
        CHECK_CARRIED(r, "-");
    }
    {  // slots already holding the same item grow, capped at the stack limit; slots with another item are skipped
        Rig r;
        r.put(10, S("stone", 64));
        r.put(11, S("stone", 63));
        r.put(12, S("stone", 63));
        r.put(13, S("dirt", 5));
        r.click(10);
        drag(r, 0, {11, 12, 13});
        CHECK_SLOT(r, 11, "stonex64");
        CHECK_SLOT(r, 12, "stonex64");
        CHECK_SLOT(r, 13, "dirtx5");
        CHECK_CARRIED(r, "stonex62");
    }
    {  // dragging over one slot is just a click
        Rig r;
        r.put(10, S("stone", 10));
        r.click(10);
        drag(r, 0, {11});
        CHECK_SLOT(r, 11, "stonex10");
        CHECK_CARRIED(r, "-");
        Rig q;
        q.put(10, S("stone", 10));
        q.click(10);
        drag(q, 1, {11});  // right button: one
        CHECK_SLOT(q, 11, "stonex1");
        CHECK_CARRIED(q, "stonex9");
    }
    {  // slots that cannot take the item (armor) are not part of the drag
        Rig r;
        r.put(10, S("stone", 6));
        r.click(10);
        drag(r, 0, {5, 11, 12});
        CHECK_SLOT(r, 5, "-");
        CHECK_SLOT(r, 11, "stonex3");
        CHECK_SLOT(r, 12, "stonex3");
    }
    {  // creative: the middle button fills every slot to its maximum
        Rig c(true);
        c.put(10, S("stone", 1));
        c.click(10);
        drag(c, 2, {11, 12});
        CHECK_SLOT(c, 11, "stonex64");
        CHECK_SLOT(c, 12, "stonex64");
        Rig s(false);
        s.put(10, S("stone", 5));
        s.click(10);
        drag(s, 2, {11, 12});  // not allowed in survival: nothing happens
        CHECK_SLOT(s, 11, "-");
        CHECK_CARRIED(s, "stonex5");
    }
    {  // an empty cursor never drags
        Rig r;
        drag(r, 0, {11, 12});
        CHECK_SLOT(r, 11, "-");
    }
}

void test_menu_double_click() {
    {  // the double click gathers matching stacks onto the cursor, scanning from slot 0 up
        Rig r;
        r.put(10, S("cobblestone", 20));
        r.put(11, S("cobblestone", 30));
        r.put(12, S("dirt", 30));
        r.put(kHot, S("cobblestone", 30));
        r.put(20, S("cobblestone", 1));
        r.click(10);  // the first click picked up 20
        r.click(10, 0, ClickType::PickupAll);
        // The cursor takes up to 64: 20 + 30 (slot 11) + 14 of slot 20/hotbar in slot order (20 before 36).
        CHECK_CARRIED(r, "cobblestonex64");
        CHECK_SLOT(r, 11, "-");
        CHECK_SLOT(r, 20, "-");
        CHECK_SLOT(r, kHot, "cobblestonex17");
        CHECK_SLOT(r, 12, "dirtx30");
    }
    {  // full stacks are left for the second pass
        Rig r;
        r.put(10, S("cobblestone", 5));
        r.put(11, S("cobblestone", 64));
        r.put(12, S("cobblestone", 10));
        r.click(10);
        r.click(10, 0, ClickType::PickupAll);
        CHECK_SLOT(r, 12, "-");               // the partial stack is taken first (5 + 10 = 15)
        CHECK_SLOT(r, 11, "cobblestonex15");  // then the full one gives what is still needed: 64 - 15 = 49
        CHECK_CARRIED(r, "cobblestonex64");
    }
    {  // nothing on the cursor: nothing is gathered
        Rig r;
        r.put(10, S("cobblestone", 5));
        r.put(11, S("cobblestone", 5));
        r.click(10, 0, ClickType::PickupAll);
        CHECK_CARRIED(r, "-");
        CHECK_SLOT(r, 11, "cobblestonex5");
    }
}

static int countNamed(Inventory& inventory, const char* name) {
    int n = 0;
    for (int i = 0; i < 36; ++i) n += !inventory.item(i).isEmpty() && inventory.item(i).type().name == name ? inventory.item(i).count : 0;
    return n;
}

void test_menu_crafting() {
    {  // the Wii's crafting menu on a server: made by clicks, each told (else the server never knows of the planks)
        Rig r;
        r.put(kHot, S("oak_log", 3));
        int told = 0;
        r.menu->onClicked = [&](int, int, ClickType, const std::vector<std::pair<int, ItemStack>>&, const ItemStack&) { ++told; };
        r.menu->craftByClicks({0, -1, -1, -1});
        CHECK(told == 4);  // (up, one down, the rest back, the result)
        CHECK_SLOT(r, kHot, "oak_logx2");
        CHECK_SLOT(r, 1, "-");
        CHECK_CARRIED(r, "-");
        CHECK(countNamed(r.inventory, "oak_planks") == 4 && r.dropped.empty());
        int from = -1;
        for (int i = 0; i < 36; ++i) if (!r.inventory.item(i).isEmpty() && r.inventory.item(i).type().name == "oak_planks") from = i;
        r.menu->craftByClicks({from, -1, from, -1});  // (two cells from one stack)
        CHECK(countNamed(r.inventory, "stick") == 4 && countNamed(r.inventory, "oak_planks") == 2 && r.dropped.empty());
        r.menu->craftByClicks({0, from, -1, -1});  // (makes nothing: all of it comes back)
        CHECK(countNamed(r.inventory, "oak_log") == 2 && countNamed(r.inventory, "oak_planks") == 2 && r.dropped.empty());
        CHECK_CARRIED(r, "-");
    }
    {  // one log makes four planks; taking the result uses the log up
        Rig r;
        r.put(1, S("oak_log", 3));
        CHECK_SLOT(r, kRes, "oak_planksx4");
        r.click(kRes);
        CHECK_CARRIED(r, "oak_planksx4");
        CHECK_SLOT(r, 1, "oak_logx2");
        CHECK_SLOT(r, kRes, "oak_planksx4");  // still craftable
        r.click(kRes);                       // the cursor holds planks: same item, 4 + 4
        CHECK_CARRIED(r, "oak_planksx8");
        CHECK_SLOT(r, 1, "oak_logx1");
        r.click(kRes);
        CHECK_CARRIED(r, "oak_planksx12");
        CHECK_SLOT(r, 1, "-");
        CHECK_SLOT(r, kRes, "-");
    }
    {  // the result does not fit on a different carried stack
        Rig r;
        r.put(1, S("oak_log"));
        r.put(10, S("stone", 3));
        r.click(10);
        r.click(kRes);
        CHECK_CARRIED(r, "stonex3");
        CHECK_SLOT(r, 1, "oak_logx1");
    }
    {  // the result slot cannot be filled by hand
        Rig r;
        r.put(10, S("stone", 3));
        r.click(10);
        r.click(kRes);
        CHECK_SLOT(r, kRes, "-");
        CHECK_CARRIED(r, "stonex3");
    }
    {  // a full cursor stack (64 planks) cannot take more
        Rig r;
        r.put(1, S("oak_log", 2));
        r.put(10, S("oak_planks", 62));
        r.click(10);
        r.click(kRes);
        CHECK_CARRIED(r, "oak_planksx62");  // 4 do not fit (62 + 4 > 64): refused
        CHECK_SLOT(r, 1, "oak_logx2");
    }
    {  // shift-click on the result crafts as many as the grid allows, into the inventory
        Rig r;
        r.put(2, S("oak_log", 3));
        r.click(kRes, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 2, "-");
        CHECK_SLOT(r, kRes, "-");
        int planks = 0;
        for (int i = 9; i < 45; ++i) {
            if (!r.at(i).isEmpty() && r.at(i).type().name == "oak_planks") planks += r.at(i).count;
        }
        CHECK(planks == 12);
        CHECK(r.dropped.empty());
    }
    {  // shift-click crafts into the hotbar first? No: result goes to the end of the inventory, reversed (hotbar last slot first)
        Rig r;
        r.put(1, S("oak_log", 1));
        r.click(kRes, 0, ClickType::QuickMove);
        CHECK_SLOT(r, 44, "oak_planksx4");  // the result is moved into slots 9..44 from the back
    }
    {  // sticks: two planks one above the other, anywhere in the grid
        Rig r;
        r.put(1, S("oak_planks", 2));
        r.put(3, S("oak_planks", 2));
        CHECK_SLOT(r, kRes, "stickx4");
        Rig r2;
        r2.put(2, S("oak_planks"));
        r2.put(4, S("oak_planks"));
        CHECK_SLOT(r2, kRes, "stickx4");
        Rig side;  // side by side: no recipe
        side.put(1, S("oak_planks"));
        side.put(2, S("oak_planks"));
        CHECK_SLOT(side, kRes, "-");
        Rig diag;  // diagonal: none either
        diag.put(1, S("oak_planks"));
        diag.put(4, S("oak_planks"));
        CHECK_SLOT(diag, kRes, "-");
    }
    {  // a crafting table needs four planks in a square; three do not
        Rig r;
        r.put(1, S("oak_planks"));
        r.put(2, S("oak_planks"));
        r.put(3, S("oak_planks"));
        CHECK_SLOT(r, kRes, "-");
        r.put(4, S("oak_planks"));
        CHECK_SLOT(r, kRes, "crafting_tablex1");
        r.click(kRes);
        CHECK_CARRIED(r, "crafting_tablex1");
        CHECK_SLOT(r, 1, "-");
        CHECK_SLOT(r, 4, "-");
        CHECK_SLOT(r, kRes, "-");
    }
    {  // an item in the grid that has no recipe leaves the result empty, and taking items back removes the result
        Rig r;
        r.put(1, S("stone"));
        CHECK_SLOT(r, kRes, "-");
        r.put(1, S("oak_log"));
        CHECK_SLOT(r, kRes, "oak_planksx4");
        r.click(1);  // pick the log up again
        CHECK_SLOT(r, kRes, "-");
    }
    {  // closing the menu puts the grid and the cursor stack back into the inventory
        Rig r;
        r.put(1, S("stone", 5));
        r.put(10, S("dirt", 3));
        r.click(10);
        r.menu->removed();
        int stone = r.inventory.countOf(itemNamed("stone")), dirt = r.inventory.countOf(itemNamed("dirt"));
        CHECK(stone == 5 && dirt == 3 && r.dropped.empty());
        CHECK_SLOT(r, kRes, "-");
        CHECK_CARRIED(r, "-");
        // ... or drops what does not fit
        Rig f;
        for (int i = 0; i < 36; ++i) f.inventory.item(i) = S("dirt", 64);
        f.put(2, S("stone", 5));
        f.menu->removed();
        CHECK(f.droppedCount("stone") == 5);
    }
}

void test_menu_misc() {
    {  // a stack that is too big for the slot's limit is refused on swap (armor slot holds 1)
        Rig r;
        r.put(10, S("iron_helmet"));
        r.put(11, S("iron_helmet"));
        r.click(10);
        r.click(5);  // helmet slot, empty: fine
        r.click(11);
        r.click(5);  // swap a helmet with the worn one
        CHECK_SLOT(r, 5, "iron_helmetx1");
        CHECK_CARRIED(r, "iron_helmetx1");
    }
    {  // the curse of binding: the helmet does not come off, but for a creative player
        Rig r;
        ItemStack helmet = S("iron_helmet");
        setEnchantments(helmet, {{"binding_curse", 1}});
        r.put(5, helmet);
        r.click(5);
        CHECK_SLOT(r, 5, "iron_helmetx1");
        CHECK_CARRIED(r, "-");
        MenuPlayer creative = r.menu->player();
        CHECK(!r.menu->slot(5).mayPickup(creative));
        creative.infiniteMaterials = true;
        CHECK(r.menu->slot(5).mayPickup(creative));
    }
    {  // hotbar slot numbers
        CHECK(InventoryMenu::isHotbarSlot(36) && InventoryMenu::isHotbarSlot(44) && InventoryMenu::isHotbarSlot(45));
        CHECK(!InventoryMenu::isHotbarSlot(35) && !InventoryMenu::isHotbarSlot(0));
    }
    {  // slot layout of the game's InventoryMenu
        Rig r;
        const InventoryMenu& m = *r.menu;
        CHECK(m.slotCount() == 46);
        CHECK(m.slot(0).x == 154 && m.slot(0).y == 28);
        CHECK(m.slot(1).x == 98 && m.slot(1).y == 18 && m.slot(4).x == 116 && m.slot(4).y == 36);
        CHECK(m.slot(5).x == 8 && m.slot(5).y == 8 && m.slot(8).y == 62);
        CHECK(m.slot(9).x == 8 && m.slot(9).y == 84 && m.slot(35).x == 8 + 8 * 18 && m.slot(35).y == 84 + 36);
        CHECK(m.slot(36).x == 8 && m.slot(36).y == 142 && m.slot(44).x == 8 + 8 * 18);
        CHECK(m.slot(45).x == 77 && m.slot(45).y == 62);
        CHECK(m.slot(5).container == &r.inventory && m.slot(5).slot == Inventory::kHead && m.slot(8).slot == Inventory::kFeet);
        CHECK(m.slot(9).slot == 9 && m.slot(36).slot == 0 && m.slot(45).slot == Inventory::kOffhand);
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Recipes

void setOne(std::vector<ItemStack>& grid, int index, const char* name) { grid[static_cast<std::size_t>(index)] = S(name); }

// The blocks of a world played here that hold items: which blocks they are, a furnace (fuel burns, things cook at the speed of its kind, the experience owed, what is saved), a double
// chest as one container, and the windows working on them: a crafting table that works out its own result and gives its grid back, a furnace window that takes only what a furnace
// takes, a chest window that shows the block's own container.
void test_local_containers() {
    CHECK(storageKindOf("chest") == StorageKind::Chest && storageKindOf("trapped_chest") == StorageKind::Chest && storageKindOf("barrel") == StorageKind::Barrel);
    CHECK(storageKindOf("red_shulker_box") == StorageKind::Shulker && storageKindOf("dropper") == StorageKind::Dispenser && storageKindOf("ender_chest") == StorageKind::EnderChest);
    CHECK(storageKindOf("blast_furnace") == StorageKind::BlastFurnace && storageKindOf("smoker") == StorageKind::Smoker && storageKindOf("stone") == StorageKind::None);
    CHECK(storageSlotCount(StorageKind::Chest) == 27 && storageSlotCount(StorageKind::Hopper) == 5 && storageSlotCount(StorageKind::Furnace) == 3);
    {  // a lectern holds one book (not a container kind of its own: hoppers do not reach it); its signal is its page's place in a three-page book
        ItemStack three = S("book", 1);  // (the minimal item set has no written_book; only the components matter here)
        three.components = "{\"minecraft:written_book_content\":{pages:[\"a\",\"b\",\"c\"]}}";
        CHECK(storageSlotCount(StorageKind::Lectern) == 1 && storageKindOf("lectern") == StorageKind::None);
        CHECK(lecternSignal(three, 0) == 1 && lecternSignal(three, 1) == 8 && lecternSignal(three, 2) == 15);
        CHECK(lecternSignal(S("book", 1), 0) == 15);  // (no pages in it: one, a signal of 15)
        // The reader: the page texts, and the arrows stop at the first and the last page.
        const std::vector<std::string> texts = lecternPages(three);
        CHECK(texts.size() == 3 && texts[0] == "a" && texts[2] == "c" && lecternPages(S("book", 1)).empty());
        CHECK(lecternTurn(three, 0, -1) == 0 && lecternTurn(three, 0, 1) == 1 && lecternTurn(three, 1, 5) == 2 && lecternTurn(three, 2, 1) == 2);
        // The title a book is signed with: 15 characters, trimmed after the cut; blank is "" (Sign and Close is off).
        CHECK(bookSignTitle("  My Book  ") == "My Book" && bookSignTitle(" \t ").empty() && bookSignTitle("").empty());
        CHECK(bookSignTitle("abcdefghijklmnopq") == "abcdefghijklmno" && bookSignTitle("abcdefghijklmn o pq") == "abcdefghijklmn");
        std::string accents, fifteen;  // 17 of e-acute (2 bytes each): 15 characters, 30 bytes
        for (int i = 0; i < 17; ++i) accents += "\xC3\xA9";
        for (int i = 0; i < 15; ++i) fifteen += "\xC3\xA9";
        CHECK(bookSignTitle(accents) == fifteen);
    }

    const auto recipes = currentRecipeManager();
    CHECK(recipes && recipes->findCooking(CookingKind::Smelting, S("cobblestone")) != nullptr && recipes->findCooking(CookingKind::Smoking, S("cobblestone")) == nullptr);

    {  // a furnace: the first tick lights the coal, 200 ticks later a stone is made, and a second one 200 after that
        BlockStorage furnace(StorageKind::Furnace);
        furnace.items.item(0) = S("cobblestone", 2);
        furnace.items.item(1) = S("coal", 1);
        FurnaceTickResult r = tickFurnace(furnace, recipes.get());
        CHECK(r.litChanged && r.lit && furnace.furnace.litTimeRemaining == 1600 && furnace.furnace.litTotalTime == 1600 && furnace.items.item(1).isEmpty());
        for (int i = 1; i < 200; ++i) r = tickFurnace(furnace, recipes.get());
        CHECK(furnace.items.item(2).count == 1 && furnace.items.item(0).count == 1 && furnace.furnace.cookingProgress == 0);
        for (int i = 0; i < 200; ++i) tickFurnace(furnace, recipes.get());
        CHECK(furnace.items.item(2).count == 2 && furnace.items.item(0).isEmpty() && furnace.furnace.recipesUsed.size() == 1 && furnace.furnace.recipesUsed.begin()->second == 2);
        bool wentOut = false;
        for (int i = 0; i < 1400; ++i) {
            r = tickFurnace(furnace, recipes.get());
            if (r.litChanged && !r.lit) wentOut = true;
        }
        CHECK(wentOut && furnace.furnace.litTimeRemaining == 0);
        // the experience owed: 2 x 0.1 = 0.2, the fraction of it paid with that chance
        FurnaceState owed = furnace.furnace;
        CHECK(collectFurnaceExperience(owed, recipes.get(), 0.1f) == 1 && owed.recipesUsed.empty());
        owed = furnace.furnace;
        CHECK(collectFurnaceExperience(owed, recipes.get(), 0.5f) == 0);
    }
    {  // a blast furnace burns fuel and cooks twice as fast; a smoker has no recipe for stone and so does not light its fuel
        BlockStorage blast(StorageKind::BlastFurnace);
        blast.items.item(0) = S("cobblestone", 1);
        blast.items.item(1) = S("coal", 1);
        tickFurnace(blast, recipes.get());
        CHECK(blast.furnace.litTimeRemaining == 800);
        for (int i = 1; i < 100; ++i) tickFurnace(blast, recipes.get());
        CHECK(blast.items.item(2).count == 1);
        BlockStorage smoker(StorageKind::Smoker);
        smoker.items.item(0) = S("cobblestone", 1);
        smoker.items.item(1) = S("coal", 1);
        tickFurnace(smoker, recipes.get());
        CHECK(smoker.furnace.litTimeRemaining == 0 && smoker.items.item(1).count == 1 && smoker.items.item(2).isEmpty());
        // a full output stops the cooking: the fuel is not lit
        BlockStorage full(StorageKind::Furnace);
        full.items.item(0) = S("cobblestone", 1);
        full.items.item(1) = S("coal", 1);
        full.items.item(2) = S("stone", 64);
        tickFurnace(full, recipes.get());
        CHECK(full.furnace.litTimeRemaining == 0 && full.items.item(1).count == 1 && full.items.item(0).count == 1);
    }
    {  // what a world keeps of them
        BlockStorages storages;
        storages.ensure({3, 64, -5}, StorageKind::Chest).items.item(4) = S("stone", 7);
        BlockStorage& f = storages.ensure({1, 70, 2}, StorageKind::Furnace);
        f.items.item(0) = S("cobblestone", 3);
        f.furnace.litTimeRemaining = 123;
        f.furnace.cookingProgress = 45;
        f.furnace.cookingTotalTime = 200;
        f.furnace.recipesUsed["stone_from_cobblestone"] = 2;
        storages.ensure({9, 9, 9}, StorageKind::Barrel);  // (empty: kept, or a structure's chest would fill again)
        BlockStorages back;
        back.fromNbt(storages.toNbt());
        CHECK(back.size() == 3 && back.find({3, 64, -5}) != nullptr && back.find({3, 64, -5})->items.item(4).count == 7 && back.find({9, 9, 9}) != nullptr);
        BlockStorage* g = back.find({1, 70, 2});
        CHECK(g != nullptr && g->kind == StorageKind::Furnace && g->items.item(0).count == 3 && g->furnace.litTimeRemaining == 123 && g->furnace.cookingProgress == 45 &&
              g->furnace.cookingTotalTime == 200 && g->furnace.recipesUsed.at("stone_from_cobblestone") == 2);
        // maps: MapItemSavedData.createFresh's grid squares, the colours by brightness, the save
        CHECK(createMap(0, 0, 0, 0).centerX == 0 && createMap(100, -100, 0, 0).centerX == 128 && createMap(100, -100, 0, 0).centerZ == -128 &&
              createMap(0, 0, 1, 0).centerX == 64 && createMap(-200, 0, 2, 1).centerX == -320 && createMap(-200, 0, 2, 1).dimension == 1);
        {
            const std::filesystem::path dir = std::filesystem::temp_directory_path() / "falcon_map_colors_test";
            std::filesystem::create_directories(dir);
            { std::ofstream(dir / "map-colors.txt") << "colors 0 7fb238 f7e9a3\nminecraft:stone 2\n"; }
            MapColors colors;
            CHECK(colors.load(dir, blockRegistry()) && colors.loaded());
            CHECK(colors.rgb(1 * 4 + 2) == 0x7fb238 && colors.rgb(1 * 4 + 1) == ((0x7f * 220 / 255) << 16 | (0xb2 * 220 / 255) << 8 | (0x38 * 220 / 255)) && colors.rgb(3) == 0);
            if (const auto stone = blockRegistry().find("stone")) CHECK(colors.of(*stone) == 2);
            std::filesystem::remove_all(dir);
        }
        MapData painted = createMap(5, 5, 3, 2);
        painted.locked = true;
        painted.colors[77] = 45;
        const MapData back2 = MapData::fromNbt(painted.toNbt());
        CHECK(back2.centerX == painted.centerX && back2.scale == 3 && back2.dimension == 2 && back2.locked && back2.colors[77] == 45 && back2.colors[78] == 0);
        // a sign's text and a banner's patterns (no items, kept all the same)
        BlockStorages more;
        more.ensure({0, 1, 2}, StorageKind::Sign).data.put("is_waxed", NbtTag::ofBool(true));
        more.ensure({5, 6, 7}, StorageKind::Banner).data.put("patterns", NbtTag::ofList({NbtTag::ofString("x")}));
        BlockStorages again;
        again.fromNbt(more.toNbt());
        CHECK(again.size() == 2 && again.find({0, 1, 2})->kind == StorageKind::Sign && again.find({0, 1, 2})->data.getInt("is_waxed") == 1 &&
              again.find({5, 6, 7})->data.get("patterns") != nullptr && storageKindOf("oak_sign") == StorageKind::None);
        // a chiseled bookshelf's book in slot 4 (the last kind a world keeps: the load bound) and the slot a point of its front face is under
        BlockStorages shelves;
        shelves.ensure({4, 60, 4}, StorageKind::Bookshelf).items.item(4) = S("book", 1);
        shelves.find({4, 60, 4})->data.put("last_interacted_slot", NbtTag::ofInteger(NbtTag::Type::Int, 4));
        BlockStorages shelvesBack;
        shelvesBack.fromNbt(shelves.toNbt());
        CHECK(shelvesBack.find({4, 60, 4}) != nullptr && shelvesBack.find({4, 60, 4})->kind == StorageKind::Bookshelf && shelvesBack.find({4, 60, 4})->items.item(4).count == 1 &&
              shelvesBack.find({4, 60, 4})->items.item(3).isEmpty() && storageSlotCount(StorageKind::Bookshelf) == 6);
        CHECK(shelvesBack.find({4, 60, 4})->data.getInt("last_interacted_slot", -1) == 4);  // (the comparator's slot is kept too)
        CHECK(chiseledBookshelfSlot(0.1, 0.9) == 0 && chiseledBookshelfSlot(0.5, 0.9) == 1 && chiseledBookshelfSlot(0.9, 0.9) == 2 && chiseledBookshelfSlot(0.1, 0.1) == 3 &&
              chiseledBookshelfSlot(0.9, 0.1) == 5);
        // a shelf: three slots by column, a shelf's item kept past a save (the kind after Lectern); a chiseled bookshelf's comparator reads the last slot changed plus one
        BlockStorages shelfStore;
        shelfStore.ensure({2, 61, 2}, StorageKind::Shelf).items.item(2) = S("stick", 3);
        BlockStorages shelfBack;
        shelfBack.fromNbt(shelfStore.toNbt());
        CHECK(shelfBack.find({2, 61, 2}) != nullptr && shelfBack.find({2, 61, 2})->kind == StorageKind::Shelf && shelfBack.find({2, 61, 2})->items.item(2).count == 3 &&
              storageSlotCount(StorageKind::Shelf) == 3 && shelfSlot(0.1) == 0 && shelfSlot(0.34) == 1 && shelfSlot(0.99) == 2);
        CHECK(isShelfBlock("oak_shelf") && isShelfBlock("pale_oak_shelf") && !isShelfBlock("shelf_mushroom") && !isShelfBlock("oak_planks"));
        CHECK(chiseledBookshelfSignal(-1) == 0 && chiseledBookshelfSignal(0) == 1 && chiseledBookshelfSignal(5) == 6);
        // a shelf's comparator: a bit per occupied slot; the items sit a quarter block back from the centre, slot 0 on the viewer's left (ShelfRenderer)
        SimpleContainer shelfOne(3), shelfTwo(3);
        shelfOne.item(2) = S("stick", 1);
        shelfTwo.item(0) = S("stick", 1);
        shelfTwo.item(2) = S("stick", 1);
        const auto near = [](const std::array<double, 2>& a, double x, double z) { return std::abs(a[0] - x) < 1e-9 && std::abs(a[1] - z) < 1e-9; };
        CHECK(shelfSignal(shelfOne) == 4 && shelfSignal(shelfTwo) == 5);
        CHECK(near(shelfItemOffset(2, 0), -0.3125, -0.25) && near(shelfItemOffset(0, 0), 0.3125, 0.25) && near(shelfItemOffset(3, 0), 0.25, -0.3125) &&
              near(shelfItemOffset(1, 2), -0.25, -0.3125));
    }
    {  // a double chest: the first half's slots then the second's
        SimpleContainer a(27), b(27);
        CompoundContainer both(a, b);
        both.item(30) = S("stone", 2);
        both.item(5) = S("dirt", 1);
        CHECK(both.size() == 54 && b.item(3).count == 2 && a.item(5).count == 1);
    }
    Inventory inventory;
    MenuPlayer player;
    player.inventory = &inventory;
    std::vector<ItemStack> dropped;
    player.dropHook = [&](const ItemStack& s) { dropped.push_back(s); };
    {  // a crafting table: a log in the grid shows four planks, taking them uses the log; shift-click makes everything
        RemoteMenu table(player, RemoteMenuKind::Crafting, 0, 1, nullptr, true);
        CHECK(table.containerSlots() == 10 && table.slotCount() == 10 + 36 && table.slot(0).x == 124 && table.slot(1).x == 30 && table.slot(9).x == 30 + 2 * 18 && table.slot(9).y == 17 + 2 * 18);
        table.slot(1).set(S("oak_log", 3));
        CHECK(table.slot(0).getItem().count == 4 && table.slot(0).getItem().item == itemNamed("oak_planks"));
        table.clicked(0, 0, ClickType::Pickup);
        CHECK(table.carried().count == 4 && table.slot(1).getItem().count == 2 && table.slot(0).getItem().count == 4);  // (the next result is already there)
        table.clicked(kOutsideSlot, 0, ClickType::Pickup);  // drop the planks again
        CHECK(table.carried().isEmpty() && dropped.size() == 1 && dropped[0].count == 4);
        table.clicked(0, 0, ClickType::QuickMove);  // shift-click: the other two logs become eight planks in the inventory
        int planks = 0;
        for (int i = 0; i < Inventory::kSize; ++i) planks += inventory.item(i).item == itemNamed("oak_planks") ? inventory.item(i).count : 0;
        CHECK(planks == 8 && !table.slot(1).hasItem() && !table.slot(0).hasItem());
        table.slot(5).set(S("stone", 3));  // closing gives the grid back
        table.removed();
        int stones = 0;
        for (int i = 0; i < Inventory::kSize; ++i) stones += inventory.item(i).item == itemNamed("stone") ? inventory.item(i).count : 0;
        CHECK(stones == 3 && !table.slot(5).hasItem());
    }
    {  // a stonecutter: stone lists its two cuts, nothing is made until one is chosen, taking uses one stone, shift-click cuts the rest, an empty input clears the list
        Inventory inv3;
        player.inventory = &inv3;
        RemoteMenu cutter(player, RemoteMenuKind::Stonecutter, 0, 1, nullptr, true);
        int taken = 0;
        cutter.onOutputTaken = [&] { ++taken; };
        CHECK(cutter.slotCount() == 2 + 36 && cutter.slot(0).x == 20 && cutter.slot(1).x == 143);
        cutter.setCarried(S("stone", 3));
        cutter.clicked(0, 0, ClickType::Pickup);  // put down from the cursor
        CHECK(cutter.carried().isEmpty() && cutter.slot(0).getItem().count == 3);
        CHECK(cutter.cuts().size() == 2 && cutter.selectedCut() == -1 && !cutter.slot(1).hasItem());
        CHECK(!cutter.selectCut(2) && cutter.selectCut(0) && cutter.slot(1).getItem().count == 2 && cutter.slot(1).getItem().item == itemNamed("stone_slab"));
        cutter.clicked(1, 0, ClickType::Pickup);
        CHECK(cutter.carried().count == 2 && cutter.slot(0).getItem().count == 2 && cutter.slot(1).getItem().count == 2 && taken == 1);
        cutter.clicked(1, 0, ClickType::QuickMove);  // the other two stones: four more slabs into the inventory
        int slabs = 0;
        for (int i = 0; i < Inventory::kSize; ++i) slabs += inv3.item(i).item == itemNamed("stone_slab") ? inv3.item(i).count : 0;
        CHECK(slabs == 4 && !cutter.slot(0).hasItem() && !cutter.slot(1).hasItem() && cutter.cuts().empty() && cutter.selectedCut() == -1);
        inv3.item(12) = S("stone", 5);
        cutter.clicked(2 + 3, 0, ClickType::QuickMove);  // (inventory slot 12 is menu slot 2 + 3): stone goes into the input
        CHECK(cutter.slot(0).getItem().count == 5 && cutter.cuts().size() == 2);
        cutter.removed();  // closing gives the input back
        int stone = 0;
        for (int i = 0; i < Inventory::kSize; ++i) stone += inv3.item(i).item == itemNamed("stone") ? inv3.item(i).count : 0;
        CHECK(stone == 5 && !cutter.slot(0).hasItem());
        // A server's: its own cuts are offered and its choice shown, but the result is what it puts there, and closing leaves the input to it.
        const auto told = std::make_shared<StationRecipes>();
        told->cuts.resize(2);
        for (CookingRecipe& r : told->cuts) r.kind = CookingKind::Stonecutting, r.ingredient.items = {itemId(itemNamed("dirt"))}, r.result = S("stone_slab", 2);
        RemoteMenu far(player, RemoteMenuKind::Stonecutter, 0, 7);
        far.setOfServer(told);
        far.setCarried(S("dirt", 4));
        far.clicked(0, 0, ClickType::Pickup);
        CHECK(far.cuts().size() == 2 && far.selectedCut() == -1 && far.selectCut(1) && !far.slot(1).hasItem());
        far.setData(0, 0);
        CHECK(far.selectedCut() == 0);
        far.removed();
        CHECK(inv3.countOf(itemNamed("dirt")) == 0);
        player.inventory = &inventory;
    }
    {  // a loom: a banner and a dye show the tag's patterns; the one chosen goes on top in the dye's colour; taking it uses a banner and a dye
        Inventory inv7;
        player.inventory = &inv7;
        RemoteMenu loom(player, RemoteMenuKind::Loom, 0, 1, nullptr, true);
        loom.loomPatternsFor = [](const ItemStack& item) { return item.isEmpty() ? std::vector<std::string>{"stripe_top", "cross"} : std::vector<std::string>{"flower"}; };
        int taken = 0;
        loom.onOutputTaken = [&] { ++taken; };
        CHECK(loom.slotCount() == 4 + 36 && loom.slot(3).x == 143 && loom.slot(0).mayPlace(S("white_banner")) && !loom.slot(0).mayPlace(S("red_dye")) &&
              loom.slot(1).mayPlace(S("red_dye")) && loom.slot(2).mayPlace(S("flower_banner_pattern")) && !loom.slot(3).mayPlace(S("white_banner")));
        loom.slot(0).set(S("white_banner", 2));
        // componentValue: a component's value alone, in the command form and the game's own
        CHECK(componentValue("[fireworks={flight_duration:2,explosions:[{shape:\"star\"}]},max_stack_size=1]", "fireworks") == "{flight_duration:2,explosions:[{shape:\"star\"}]}");
        CHECK(componentValue("{\"minecraft:charged_projectiles\":[{id:\"minecraft:arrow\",count:1}]}", "charged_projectiles") == "[{id:\"minecraft:arrow\",count:1}]");
        CHECK(componentValue("[max_stack_size=1]", "fireworks").empty());
        CHECK(loom.loomPatterns().empty());
        loom.slot(1).set(S("red_dye", 1));
        CHECK(loom.loomPatterns().size() == 2 && loom.selectedPattern() == -1 && !loom.slot(3).hasItem());
        CHECK((loom.selectPattern(1) && loom.slot(3).hasItem() && bannerPatterns(loom.slot(3).getItem()) == std::vector<std::pair<std::string, std::string>>{{"cross", "red"}}));
        loom.clicked(3, 0, ClickType::Pickup);
        CHECK(loom.carried().count == 1 && loom.slot(0).getItem().count == 1 && !loom.slot(1).hasItem() && !loom.slot(3).hasItem() && loom.loomPatterns().empty() && taken == 1);
        ItemStack striped = loom.carried();
        loom.setCarried(ItemStack());
        loom.slot(1).set(S("blue_dye", 1));
        loom.slot(2).set(S("flower_banner_pattern"));  // (the only pattern it offers is chosen by itself)
        CHECK(loom.loomPatterns().size() == 1 && loom.selectedPattern() == 0 && bannerPatterns(loom.slot(3).getItem()).size() == 1);
        loom.slot(0).set(striped);
        CHECK((bannerPatterns(loom.slot(3).getItem()) == std::vector<std::pair<std::string, std::string>>({{"cross", "red"}, {"flower", "blue"}})));
        setBannerPatterns(striped, {{"cross", "red"}, {"cross", "red"}, {"cross", "red"}, {"cross", "red"}, {"cross", "red"}, {"cross", "red"}});
        loom.slot(0).set(striped);
        CHECK(loom.loomFull() && !loom.slot(3).hasItem());
        loom.removed();
        CHECK(inv7.countOf(itemNamed("white_banner")) == 1 && inv7.countOf(itemNamed("flower_banner_pattern")) == 1);
        player.inventory = &inventory;
    }
    {  // a grindstone: two worn pickaxes make one with what both had left and 5 % more; it takes only worn or enchanted things; taking empties both
        Inventory inv4;
        player.inventory = &inv4;
        RemoteMenu grind(player, RemoteMenuKind::Grindstone, 0, 1, nullptr, true);
        CHECK(grind.slotCount() == 3 + 36 && grind.slot(2).x == 129 && !grind.slot(0).mayPlace(S("stone")) && grind.slot(0).mayPlace(S("diamond_pickaxe")));
        ItemStack a = S("diamond_pickaxe"), b = S("diamond_pickaxe");
        a.damage = 1000;
        b.damage = 1200;
        grind.slot(0).set(a);
        CHECK(!grind.slot(2).hasItem() && grind.stationError());
        grind.slot(1).set(b);
        // left: 561 + 361 + 1561 * 5 / 100 (78) = 1000 -> damage 561
        CHECK(grind.slot(2).hasItem() && grind.slot(2).getItem().damage == 561 && !grind.stationError());
        ItemStack enchanted = S("diamond_pickaxe");
        enchanted.components = "[enchantments={\"minecraft:efficiency\":3},custom_data={x:1}]";
        grind.slot(1).set(ItemStack());
        grind.slot(0).set(enchanted);
        CHECK(grind.slot(2).getItem().components == "[custom_data={x:1}]");
        grind.clicked(2, 0, ClickType::QuickMove);
        CHECK(!grind.slot(0).hasItem() && !grind.slot(2).hasItem());
        player.inventory = &inventory;
    }
    if (itemRegistry().find("netherite_upgrade_smithing_template") && itemRegistry().find("sentry_armor_trim_smithing_template")) {
        // a smithing table: the netherite upgrade keeps the base's wear; a trim goes on as a component, not twice; each input gives one
        Inventory inv5;
        player.inventory = &inv5;
        RemoteMenu smith(player, RemoteMenuKind::Smithing, 0, 1, nullptr, true);
        CHECK(smith.slotCount() == 4 + 36 && smith.slot(3).x == 98 && smith.slot(0).mayPlace(S("netherite_upgrade_smithing_template")) && !smith.slot(0).mayPlace(S("stone")));
        ItemStack pick = S("diamond_pickaxe");
        pick.damage = 7;
        smith.slot(0).set(S("netherite_upgrade_smithing_template", 2));
        smith.slot(1).set(pick);
        CHECK(!smith.slot(3).hasItem() && !smith.stationError());
        smith.slot(2).set(S("netherite_ingot", 3));
        CHECK(smith.slot(3).getItem().item == itemNamed("netherite_pickaxe") && smith.slot(3).getItem().damage == 7);
        smith.clicked(3, 0, ClickType::Pickup);
        CHECK(smith.carried().item == itemNamed("netherite_pickaxe") && smith.slot(0).getItem().count == 1 && smith.slot(2).getItem().count == 2 && !smith.slot(1).hasItem());
        smith.setCarried(ItemStack());
        smith.slot(0).set(S("sentry_armor_trim_smithing_template"));
        smith.slot(1).set(S("iron_chestplate"));
        smith.slot(2).set(S("amethyst_shard"));
        const ItemStack trimmed = smith.slot(3).getItem();
        CHECK(trimmed.item == itemNamed("iron_chestplate") && trimmed.components == "[trim={material:\"minecraft:amethyst\",pattern:\"minecraft:sentry\"}]");
        smith.slot(1).set(trimmed);
        CHECK(!smith.slot(3).hasItem() && smith.stationError());
        player.inventory = &inventory;
    }
    {  // brewing: blaze powder gives 20 brews; water + nether wart -> awkward in 400 ticks; then sugar -> swiftness, redstone -> long, gunpowder -> splash
        BlockStorage stand(StorageKind::BrewingStand);
        CHECK(storageKindOf("brewing_stand") == StorageKind::BrewingStand && stand.items.size() == 5);
        const ItemStack water = makePotionStack("potion", "water");
        CHECK(potionNameOf(water) == "water" && isBrewingContainer(water) && !isBrewingContainer(S("stone")) && isBrewingIngredient(S("nether_wart")) && !isBrewingIngredient(S("dirt")));
        stand.items.item(0) = water;
        stand.items.item(2) = water;
        stand.items.item(3) = S("nether_wart", 2);
        stand.items.item(4) = S("blaze_powder", 1);
        BrewingTickResult r = tickBrewingStand(stand);
        CHECK(stand.items.item(4).isEmpty() && stand.brewing.fuel == 19 && stand.brewing.brewTime == 400 && r.bottlesChanged && r.bottles[0] && !r.bottles[1] && r.bottles[2]);
        for (int i = 0; i < 400; ++i) r = tickBrewingStand(stand);
        CHECK(r.brewed && potionNameOf(stand.items.item(0)) == "awkward" && potionNameOf(stand.items.item(2)) == "awkward" && stand.items.item(3).count == 1);
        r = tickBrewingStand(stand);  // nether wart does nothing to awkward: no new brew
        CHECK(stand.brewing.brewTime == 0 && stand.brewing.fuel == 19);
        stand.items.item(3) = S("sugar", 1);
        for (int i = 0; i < 401; ++i) tickBrewingStand(stand);
        CHECK(potionNameOf(stand.items.item(0)) == "swiftness" && stand.items.item(3).isEmpty() && stand.brewing.fuel == 18);
        CHECK(potionNameOf(brewingMix(S("redstone"), stand.items.item(0))) == "long_swiftness");
        const ItemStack splash = brewingMix(S("gunpowder"), stand.items.item(0));
        CHECK(splash.item == itemNamed("splash_potion") && potionNameOf(splash) == "swiftness" && !hasBrewingMix(splash, S("gunpowder")) && hasBrewingMix(splash, S("dragon_breath")));
        stand.items.item(3) = S("sugar", 1);  // taking the ingredient out mid-brew stops it
        tickBrewingStand(stand);
        stand.items.item(3) = ItemStack();
        tickBrewingStand(stand);
        CHECK(stand.brewing.brewTime == 0);
        Inventory inv6;  // the window: shift-click sends blaze powder to the fuel, wart to the ingredient, bottles (one each) to the bottle slots
        player.inventory = &inv6;
        BlockStorage s2(StorageKind::BrewingStand);
        RemoteMenu menu(player, RemoteMenuKind::BrewingStand, 0, 1, &s2.items, true);
        CHECK(menu.slotCount() == 5 + 36 && menu.slot(4).x == 17 && menu.slot(1).y == 58);
        inv6.item(9) = S("blaze_powder", 3);
        inv6.item(10) = S("nether_wart", 5);
        inv6.item(11) = water;
        menu.clicked(5, 0, ClickType::QuickMove);
        menu.clicked(6, 0, ClickType::QuickMove);
        menu.clicked(7, 0, ClickType::QuickMove);
        CHECK(s2.items.item(4).count == 3 && s2.items.item(3).count == 5 && potionNameOf(s2.items.item(0)) == "water" && !menu.slot(0).mayPlace(S("stone")));
        RemoteMenuKind k;
        int rows;
        CHECK(remoteMenuKindOf("brewing_stand", k, rows) && k == RemoteMenuKind::BrewingStand);
        player.inventory = &inventory;
    }
    {  // an anvil: a worn iron chestplate mended by iron, a quarter each until it is whole (200 of 240: 4 ingots, cost 4, prior work 1); a rename alone costs 1
        Inventory inv7;
        player.inventory = &inv7;
        RemoteMenu anvil(player, RemoteMenuKind::Anvil, 0, 1, nullptr, true);
        anvil.isRepairItem = [](const ItemStack& item, const ItemStack& m) { return item.type().repairable == m.type().name; };
        anvil.experienceLevel = [] { return 30; };
        int paid = 0;
        anvil.onOutputTaken = [&] { paid += anvil.data(0); };
        ItemStack worn = S("iron_chestplate");
        worn.damage = 200;
        anvil.slot(0).set(worn);
        anvil.slot(1).set(S("iron_ingot", 5));
        const ItemStack mended = anvil.slot(2).getItem();
        CHECK(mended.damage == 0 && anvil.data(0) == 4 && mended.components == "[repair_cost=1]");
        anvil.clicked(2, 0, ClickType::Pickup);
        CHECK(paid == 4 && anvil.carried().damage == 0 && !anvil.slot(0).hasItem() && anvil.slot(1).getItem().count == 1);
        anvil.setCarried(ItemStack());
        anvil.slot(1).set(ItemStack());
        anvil.slot(0).set(S("dirt", 1));
        CHECK(!anvil.slot(2).hasItem());
        anvil.setAnvilName("Bob");
        CHECK(anvil.slot(2).getItem().customName == "Bob" && anvil.data(0) == 1);
        anvil.slot(1).set(S("stone"));  // nothing mends dirt with stone
        CHECK(!anvil.slot(2).hasItem());
        anvil.removed();
        player.inventory = &inventory;
    }
    {  // enchantments: the component read in both forms, written back; the table's costs and picks with the game's random
        ItemStack pick = S("diamond_pickaxe");
        pick.components = "[enchantments={\"minecraft:efficiency\":4,unbreaking:2},custom_data={x:1}]";
        CHECK(enchantmentLevel(pick, "efficiency") == 4 && enchantmentLevel(pick, "unbreaking") == 2 && enchantmentLevel(pick, "fortune") == 0);
        ItemStack snbt = S("diamond_pickaxe");
        snbt.components = "{\"minecraft:enchantments\":{\"minecraft:silk_touch\":1}}";
        CHECK(enchantmentLevel(snbt, "silk_touch") == 1 && isEnchanted(snbt));
        setEnchantments(snbt, {{"efficiency", 5}});
        CHECK(enchantmentLevel(snbt, "efficiency") == 5 && enchantmentLevel(snbt, "silk_touch") == 0 && snbt.components.find("minecraft:enchantments") != std::string::npos);
        ItemStack book = S("enchanted_book");
        setEnchantments(book, {{"sharpness", 3}}, true);
        CHECK(enchantmentLevel(book, "sharpness", true) == 3 && enchantmentLevel(book, "sharpness") == 0);
        ItemStack plain = S("diamond_pickaxe");
        CHECK(hasFoil(pick) && !hasFoil(plain));  // (the glint: enchanted, or the override either way)
        plain.components = "[enchantment_glint_override=true]";
        pick.components = "{\"minecraft:enchantments\":{\"minecraft:efficiency\":1},\"minecraft:enchantment_glint_override\":0b}";
        CHECK(hasFoil(plain) && !hasFoil(pick));
        for (const char* bottle : {"potion", "splash_potion", "lingering_potion"}) {  // (a potion shines, one without an effect does not)
            CHECK(hasFoil(makePotionStack(bottle, "healing")) && !hasFoil(makePotionStack(bottle, "water")) && !hasFoil(makePotionStack(bottle, "awkward")));
        }

        const auto id = [](const char* n) { return itemId(itemNamed(n)); };
        std::vector<EnchantmentDef> defs(3);
        defs[0].id = "efficiency", defs[0].weight = 10, defs[0].maxLevel = 5, defs[0].minBase = 1, defs[0].minPer = 10, defs[0].maxBase = 51, defs[0].maxPer = 10;
        defs[1].id = "silk_touch", defs[1].weight = 1, defs[1].maxLevel = 1, defs[1].minBase = 15, defs[1].maxBase = 65, defs[1].exclusive = {"fortune"};
        defs[2].id = "fortune", defs[2].weight = 2, defs[2].maxLevel = 3, defs[2].minBase = 15, defs[2].minPer = 9, defs[2].maxBase = 65, defs[2].maxPer = 9, defs[2].exclusive = {"silk_touch"};
        for (auto& d : defs) d.supported = {id("diamond_pickaxe")};
        const auto set = Enchantments::make(defs, {"efficiency", "silk_touch", "fortune"});
        worldgen::LegacyRandomSource r1(42);
        const int c0 = Enchantments::tableCost(r1, 0, 15, pick), c1 = Enchantments::tableCost(r1, 1, 15, pick), c2 = Enchantments::tableCost(r1, 2, 15, pick);
        CHECK(c0 >= 1 && c1 >= 1 && c2 == 30 && c0 <= c1 && c1 <= c2);  // (15 bookshelves: the third is at least 30)
        CHECK(Enchantments::tableCost(r1, 0, 15, S("stone")) == 0);
        bool sawBoth = false;
        for (int seed = 0; seed < 200; ++seed) {
            const auto list = set->tableList(seed, S("diamond_pickaxe"), 2, 30);
            CHECK(!list.empty());
            bool silk = false, fortune = false;
            for (const auto& [def, level] : list) {
                CHECK(level >= 1 && level <= def->maxLevel);
                silk = silk || def->id == "silk_touch";
                fortune = fortune || def->id == "fortune";
            }
            sawBoth = sawBoth || (silk && fortune);
            const auto again = set->tableList(seed, S("diamond_pickaxe"), 2, 30);
            CHECK(again.size() == list.size() && again.front().first == list.front().first && again.front().second == list.front().second);
        }
        CHECK(!sawBoth);  // (never silk touch with fortune)
        // The grindstone pays by each enchantment's least cost at its level, a book's stored ones too, and nothing for a curse.
        ItemStack worn = S("diamond_pickaxe"), page = S("enchanted_book");
        setEnchantments(worn, {{"efficiency", 3}, {"silk_touch", 1}, {"vanishing_curse", 1}});
        setEnchantments(page, {{"fortune", 2}}, true);
        CHECK(grindstoneWorth(*set, worn) == 21 + 15 && grindstoneWorth(*set, page) == 24 && grindstoneWorth(*set, S("diamond_pickaxe")) == 0);
    }
    {  // a furnace window on a furnace of the world: the fuel slot takes fuel only, shift-click sends things where they belong, taking the output pays the experience
        Inventory inv2;
        player.inventory = &inv2;
        BlockStorage furnace(StorageKind::Furnace);
        RemoteMenu menu(player, RemoteMenuKind::Furnace, 0, 1, &furnace.items, true);
        menu.isFuel = [](const ItemStack& s) { return fuelBurnTicks(s, StorageKind::Furnace) > 0; };
        menu.canSmelt = [&](const ItemStack& s) { return recipes->findCooking(CookingKind::Smelting, s) != nullptr; };
        int paid = 0;
        menu.onOutputTaken = [&] { ++paid; };
        CHECK(!menu.slot(1).mayPlace(S("stone")) && menu.slot(1).mayPlace(S("coal")) && !menu.slot(2).mayPlace(S("stone")));
        inv2.item(9) = S("coal", 4);
        inv2.item(10) = S("cobblestone", 5);
        inv2.item(11) = S("dirt", 2);
        menu.clicked(3, 0, ClickType::QuickMove);   // the coal: into the fuel slot
        menu.clicked(4, 0, ClickType::QuickMove);   // the cobblestone: into the input
        menu.clicked(5, 0, ClickType::QuickMove);   // the dirt: neither, so it moves along the inventory (to the hotbar)
        CHECK(furnace.items.item(1).count == 4 && furnace.items.item(0).count == 5 && furnace.items.item(2).isEmpty() && inv2.item(11).isEmpty() && inv2.item(0).count == 2);
        furnace.items.item(2) = S("stone", 3);
        menu.clicked(2, 0, ClickType::QuickMove);   // taking the output
        CHECK(paid >= 1 && furnace.items.item(2).isEmpty());
    }
    {  // a chest window shows the block's own container: what is moved shows there, nothing is a copy
        Inventory inv3;
        player.inventory = &inv3;
        SimpleContainer storage(27);
        RemoteMenu chest(player, RemoteMenuKind::Chest, 3, 1, &storage);
        inv3.item(9) = S("stone", 5);
        chest.clicked(27, 0, ClickType::QuickMove);
        CHECK(storage.item(0).count == 5 && inv3.item(9).isEmpty());
        chest.clicked(0, 0, ClickType::Pickup);
        chest.clicked(1, 0, ClickType::Pickup);
        CHECK(storage.item(1).count == 5 && storage.item(0).isEmpty());
    }
}

void test_compass_clock_lodestone() {
    // A compass turns with the player: the spawn straight ahead is picture 16 (the needle up), on the right a quarter turn on (24).
    CHECK(compassModel(compassTurn(0, 0, 0, 0, 5)) == "item/compass_16");   // facing south, spawn south: ahead
    CHECK(compassModel(compassTurn(0, 0, 0, 0, -5)) == "item/compass_00");  // facing south, spawn north: behind
    CHECK(compassModel(compassTurn(0, 0, 0, -5, 0)) == "item/compass_24");  // facing south, spawn west: on the right hand
    CHECK(compassModel(compassTurn(0, 0, 90, -5, 0)) == "item/compass_16"); // turned to face west: the same spawn is now ahead
    CHECK(compassModel(compassTurn(0, 0, 90, 0, -5)) == "item/compass_24"); // facing west, spawn north: the right hand
    CHECK(compassModel(compassTurn(0, 0, 90, 0, 5)) == "item/compass_08");   // facing west, spawn south: the left hand
    // Noon is the top of the clock (0), midnight the bottom (32), and a day later it is noon again.
    CHECK(clockModel(daycycle::timeOfDay(6000)) == "item/clock_00");
    CHECK(clockModel(daycycle::timeOfDay(18000)) == "item/clock_32");
    CHECK(clockModel(daycycle::timeOfDay(6000 + 24000)) == "item/clock_00");
    // A compass tracks the lodestone it was used on, in that dimension only (the tracker is read from its component text).
    CHECK(!trackedLodestone("", 0));
    const std::string tracked = editComponents("", {}, "lodestone_tracker", "{target:{dimension:\"minecraft:overworld\",pos:[I;-12,64,30]},tracked:1b}");
    const auto pos = trackedLodestone(tracked, 0);
    const std::array<int, 3> want = {-12, 64, 30};  // (a variable: the commas of a brace list would split the CHECK macro)
    CHECK(pos && *pos == want && !trackedLodestone(tracked, 1));

    // The player's compass eases to the spawn ahead (16), swinging past it (to 14) before it settles; once a tick, however often asked.
    ItemDials dials;
    dials.world.spawnZ = 5.0;
    const std::string compass = "compass", none;  // (by name: the built-in item set has no compass)
    std::vector<std::string> seen;
    for (int t = 1; t <= 60; ++t) {
        dials.world.gameTime = t;
        seen.push_back(dials.model(compass, none));
        CHECK(dials.model(compass, none) == seen.back());
    }
    CHECK(seen.front() == "item/compass_23" && std::count(seen.begin(), seen.end(), std::string("item/compass_14")) > 0 && seen.back() == "item/compass_16");
    // In a frame it points straight, turned with the frame; in the Nether it spins; the clock eases to noon too.
    const ItemDials::At frame{0.0, 0.0, 90.0f};
    CHECK(dials.model(compass, none, &frame) == compassModel(compassTurn(0, 0, 90, 0, 5)) && dials.model("stone", none).empty());
    dials.world.dimension = 1;
    std::set<std::string> spun;
    for (int t = 61; t <= 120; ++t) {
        dials.world.gameTime = t;
        spun.insert(dials.model(compass, none));
    }
    CHECK(spun.size() > 3);
    // Each copy's spin out of the Overworld is offset by its seed (the game's per-slot seed): the same seed, the same picture.
    dials.world.gameTime = 200;
    const std::string copyA = dials.model(compass, none, nullptr, 3), copyB = dials.model(compass, none, nullptr, 3), copyC = dials.model(compass, none, nullptr, 11);
    CHECK(copyA == copyB && copyA != copyC);
    dials.world.dimension = 0;
    dials.world.dayTime = 6000;
    for (int t = 121; t <= 300; ++t) dials.world.gameTime = t, (void)dials.model("clock", none);
    CHECK(dials.model("clock", none) == "item/clock_00" && dials.model("recovery_compass", none).rfind("item/recovery_compass_", 0) == 0);

    // The End flashes once in each 600 ticks of the day clock, at most at full brightness.
    daycycle::EndFlash flash;
    int starts = 0;
    float brightest = 0.0f;
    for (long long t = 6000; t < 6600; ++t) {
        flash.tick(t);
        starts += flash.startedThisTick() ? 1 : 0;
        brightest = std::max(brightest, flash.intensity);
    }
    CHECK(starts == 1 && brightest > 0.9f && brightest <= 1.0f && flash.duration >= 100 && flash.offset <= 200);
}

void test_boat_items() {
    // A poplar boat item is placed by spawning its species (placeBoat): the species is in the table and the mob is a boat.
    Mobs mobs(MobsHost{}, 61);
    for (const char* kind : {"poplar_boat", "poplar_chest_boat"}) {
        const Mob* boat = mobs.spawn(kind, 0.5, 0.0, 0.5, true);
        CHECK(boat != nullptr && (boat->species->traits & kMobBoat) != 0);
    }
}

void test_bundle_rules() {
    // A bundle holds 64 weight: a stone weighs 1 (max stack 64), an ender pearl 4 (max stack 16).
    ItemStack bundle = S("bundle");
    ItemStack stone = S("stone", 40);
    CHECK(bundleAdd(bundle, stone) == 40 && stone.isEmpty());
    ItemStack more = S("stone", 30);
    CHECK(bundleAdd(bundle, more) == 24 && more.count == 6);  // 24 weight left: that many fit
    ItemStack pearls = S("ender_pearl", 4);
    CHECK(bundleAdd(bundle, pearls) == 0 && pearls.count == 4);  // full
    ItemStack bundled = S("bundle", 1);
    CHECK(bundleAdd(bundle, bundled) == 0);  // no bundle in a bundle
    ItemStack last = bundleTakeLast(bundle);  // the last stack comes out whole
    CHECK(last.count == 64 && bundleContents(bundle).empty());
    ItemStack many = S("ender_pearl", 20);
    CHECK(bundleAdd(bundle, many) == 16 && many.count == 4);  // 16 pearls weigh 64
    CHECK(bundleTakeLast(bundle).count == 16 && bundleTakeLast(bundle).isEmpty());
    {  // clicks in a menu: a left click with a stack puts it in, a right click with nothing takes the last one out, and each says so
        Inventory inventory;
        MenuPlayer player;
        player.inventory = &inventory;
        std::string said;
        player.bundleSound = [&](const char* event) { said = event; };
        RemoteMenu table(player, RemoteMenuKind::Crafting, 0, 1, nullptr, true);
        table.slot(10).set(S("bundle"));
        table.slot(11).set(S("stone", 5));
        table.clicked(11, 0, ClickType::Pickup);
        table.clicked(10, 0, ClickType::Pickup);
        CHECK(table.carried().isEmpty() && said == "insert" && bundleContents(table.slot(10).getItem()).size() == 1);
        table.clicked(10, 1, ClickType::Pickup);
        CHECK(table.carried().count == 5 && said == "remove_one" && bundleContents(table.slot(10).getItem()).empty());
    }
    {  // a step on amethyst: louder the more often, quieter again after a rest
        float intensity = 0.0f, volume = 0.0f, pitch = 0.0f;
        for (int i = 0; i < 40; ++i) crystalStep(intensity, 20, 0.5f, volume, pitch);
        const float busy = volume;
        crystalStep(intensity, 4000, 0.5f, volume, pitch);
        CHECK(busy > volume && intensity <= 1.0f && volume > 0.1f && pitch > 0.5f);
    }
    // What goes in comes out with its wear, name and components; stacks that differ in them stay apart.
    ItemStack worn = S("diamond_pickaxe", 1), plain = S("diamond_pickaxe", 1);
    worn.damage = 7, worn.customName = "The \"Old\" One", worn.components = "[enchantments={\"minecraft:efficiency\":3}]";
    const ItemStack was = worn;
    ItemStack pouch = S("bundle");
    CHECK(bundleAdd(pouch, worn) == 1 && bundleAdd(pouch, plain) == 0);  // (one pickaxe fills it)
    CHECK(isSameItemSameComponents(bundleTakeLast(pouch), was));
    ItemStack named = S("stone", 2), stones = S("stone", 3);
    named.customName = "Pebble";
    CHECK(bundleAdd(pouch, stones) == 3 && bundleAdd(pouch, named) == 2 && bundleContents(pouch).size() == 2);
    // A shulker box's items as its component and back, in their slots; the game's own form is read too.
    SimpleContainer box(27);
    box.item(0) = was, box.item(26) = S("stone", 64);
    ItemStack shulker = S("bundle");  // (this registry has no shulker box; any item will do)
    shulker.components = editComponents("[dyed_color=3]", {}, "container", containerComponent(box));
    const auto inside = containerContents(shulker);
    CHECK(inside.size() == 2 && inside[0].first == 0 && isSameItemSameComponents(inside[0].second, was) && inside[1].first == 26 && inside[1].second.count == 64);
    shulker.components = "[container=[{slot:3,item:{id:\"minecraft:diamond_pickaxe\",count:1,components:{\"minecraft:enchantments\":{\"minecraft:efficiency\":3}}}}]]";
    const auto given = containerContents(shulker);
    CHECK(given.size() == 1 && given[0].first == 3 && enchantmentLevel(given[0].second, "efficiency") == 3);
    CHECK(containerContents(plain).empty());
}
