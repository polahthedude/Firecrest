// What a right click on a server is taken to do before the server answers, and how its mobs look by their entity data.
#include "test_logic.hpp"

#include "falcon/game/use_prediction.hpp"
#include "falcon/net/remote_looks.hpp"

#include <algorithm>
#include <map>
#include <string>

void testServerUse() {
    using namespace falcon;
    using enum UseResult;
    const auto items = ItemRegistry::makeMinimal();
    const auto stack = [](const char* name) {
        const auto item = itemRegistry().find(name);
        return item ? ItemStack(*item) : ItemStack();
    };
    const ItemStack none, stone = stack("stone"), apple = stack("apple"), plate = stack("iron_chestplate");
    LCHECK(!stone.isEmpty() && !apple.isEmpty() && !plate.isEmpty());
    const auto props = [](std::map<std::string, std::string> all) { return [all](const char* key) { const auto it = all.find(key); return it == all.end() ? std::string_view() : std::string_view(it->second); }; };
    const UseHand empty{&none}, block{&stone}, food{&apple}, off{&stone, true};

    net::RemotePlayer mob;
    LCHECK(predictEntityUse("villager", mob, false, empty) == Success);
    LCHECK(predictEntityUse("armor_stand", mob, false, block) == Consume);
    mob.standFlags = 16;  // a marker: the click goes through to the item
    LCHECK(predictEntityUse("armor_stand", mob, false, block) == Pass);
    LCHECK(predictEntityUse("player", mob, false, block) == Pass && predictEntityUse("zombie", mob, false, empty) == Pass);
    LCHECK(predictEntityUse("minecart", mob, false, empty) == Consume && predictEntityUse("minecart", mob, true, empty) == Pass);
    LCHECK(predictEntityUse("interaction", mob, false, empty) == Consume);
    mob.answers = true;
    LCHECK(predictEntityUse("interaction", mob, false, empty) == Success);
    UseHand sneaking = block;
    sneaking.sneaking = true;
    LCHECK(predictEntityUse("oak_boat", mob, false, empty) == Success && predictEntityUse("oak_boat", mob, false, sneaking) == Pass);

    LCHECK(predictBlockUse("oak_door", props({}), block) == Success && predictBlockUse("oak_door", props({}), off) == Pass);  // (the main hand's only)
    LCHECK(predictBlockUse("iron_door", props({}), empty) == Pass);
    LCHECK(predictBlockUse("water_cauldron", props({{"level", "3"}}), block) == Pass);
    LCHECK(predictBlockUse("composter", props({{"level", "8"}}), block) == Success && predictBlockUse("composter", props({{"level", "1"}}), block) == Pass);
    LCHECK(predictBlockUse("chiseled_bookshelf", props({{"facing", "north"}}), empty, 2) == Success && predictBlockUse("chiseled_bookshelf", props({{"facing", "north"}}), empty, 3) == Pass);
    LCHECK(predictBlockUse("redstone_wire", props({{"north", "side"}, {"south", "side"}, {"west", "none"}, {"east", "none"}}), empty) == Pass);

    LCHECK(predictItemUse(block, {}) == Pass && predictItemUse(empty, {}) == Pass);
    LCHECK(predictItemUse(UseHand{&plate}, {}) == Success);
    if (apple.type().consumable) {
        ItemUse hungry;
        hungry.canEat = true;
        LCHECK(predictItemUse(food, hungry) == Consume && predictItemUse(food, {}) == Fail);
    }

    ItemStack cooled = stone;
    LCHECK(cooldownGroup(cooled) == "stone");
    cooled.components = "[use_cooldown={cooldown_group:\"minecraft:shared\"}]";
    LCHECK(cooldownGroup(cooled) == "shared");
    cooled.components = "{\"minecraft:use_cooldown\":{seconds:1.0f,cooldown_group:\"pack:wands\"}}";
    LCHECK(cooldownGroup(cooled) == "pack:wands");
    cooled.components = "[use_cooldown={seconds:1.0f}]";
    LCHECK(cooldownGroup(cooled) == "stone");

    net::RemotePlayer look;
    LCHECK(!net::remoteBaby("zombie", look) && net::remoteSize("slime", look) == 1 && net::remoteSize("zombie", look) == 0);
    look.looks[0] = 1;
    LCHECK(net::remoteBaby("zombie", look) && net::remoteBaby("horse", look) && !net::remoteBaby("creeper", look) && !net::remoteBaby("piglin", look) && net::remoteScale("zombie", look) == 0.5f);
    look.looks[2] = 4;
    LCHECK(net::remoteSize("slime", look) == 4 && net::remoteScale("magma_cube", look) == 4.0f);
}
