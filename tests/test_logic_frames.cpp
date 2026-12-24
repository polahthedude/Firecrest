// Item frames and paintings: a frame's box on walls, floors and ceilings, what a comparator reads from it, the painting item's variant (world/hanging.hpp).
#include "falcon/world/hanging.hpp"
#include "test_logic.hpp"

#include <cmath>

using namespace falcon;

namespace {
bool near(double a, double b) { return std::abs(a - b) < 1e-9; }
}  // namespace

void testHanging() {
    // On a wall (looking south out of cell 0,64,0): thin along z, against the north side of the cell, 12/16 square.
    const Aabb wall = hanging::frameBox({0, 64, 0}, 4, false);
    LCHECK(near(wall.minZ, 0.0) && near(wall.maxZ, 0.0625));
    LCHECK(near(wall.minX, 0.125) && near(wall.maxX, 0.875) && near(wall.minY, 64.125) && near(wall.maxY, 64.875));
    // On a floor (looking up): lying flat on the bottom of the cell.
    const Aabb floor = hanging::frameBox({3, 64, 5}, 2, false);
    LCHECK(near(floor.minY, 64.0) && near(floor.maxY, 64.0625));
    LCHECK(near(floor.minX, 3.125) && near(floor.maxX, 3.875) && near(floor.minZ, 5.125) && near(floor.maxZ, 5.875));
    // On a ceiling (looking down): against the top of the cell; holding a map it is a whole block across.
    const Aabb ceiling = hanging::frameBox({0, 70, 0}, 3, true);
    LCHECK(near(ceiling.minY, 70.9375) && near(ceiling.maxY, 71.0));
    LCHECK(near(ceiling.minX, 0.0) && near(ceiling.maxX, 1.0) && near(ceiling.minZ, 0.0) && near(ceiling.maxZ, 1.0));

    // ItemFrame.getAnalogOutput: 0 empty, 1 to 8 by rotation with an item.
    LCHECK(hanging::frameSignal(false, 5) == 0);
    LCHECK(hanging::frameSignal(true, 0) == 1);
    LCHECK(hanging::frameSignal(true, 7) == 8);

    // The painting item's variant, as a command writes it and as the game's SNBT does; none without one.
    ItemStack stack;
    stack.components = "[painting/variant=\"minecraft:kebab\"]";
    LCHECK(hanging::paintingVariantOf(stack) == "kebab");
    stack.components = "[custom_name=\"x\",painting/variant=skull_and_roses]";
    LCHECK(hanging::paintingVariantOf(stack) == "skull_and_roses");
    stack.components = "{\"minecraft:painting/variant\":\"minecraft:wither\",\"minecraft:rarity\":\"rare\"}";
    LCHECK(hanging::paintingVariantOf(stack) == "wither");
    stack.components = "[custom_name=\"painting/variant\"]";
    LCHECK(hanging::paintingVariantOf(stack).empty());
    stack.components.clear();
    LCHECK(hanging::paintingVariantOf(stack).empty());
}
