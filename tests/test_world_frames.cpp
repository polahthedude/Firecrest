// A comparator reading an item frame through the block the frame hangs on (ComparatorBlock.getInputSignal), on the game's own data.
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/redstone.hpp"

#include <array>
#include <iostream>
#include <memory>
#include <string>

using namespace falcon;

// The number of failed checks.
int testFrameComparator(const BlockRegistry& blocks) {
    int failures = 0;
    const auto check = [&](bool ok, int line) {
        if (!ok) std::cerr << __FILE__ << ':' << line << ": CHECK failed\n", ++failures;
    };
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    const Block stone = blocks.find("stone").value();
    for (int x = 0; x < 16; ++x) {
        for (int z = 0; z < 16; ++z) level.setBlock(x, 60, z, stone);
    }
    // One frame, looking west out of cell (5, 61, 4) (hung on the west side of the stone at 6, 61, 4).
    std::array<int, 3> framePos{5, 61, 4};
    int frameFace = 1, signal = 0;  // (west)
    Redstone* self = nullptr;
    Redstone::Host host;
    host.setBlock = [&](int x, int y, int z, Block block) {
        const Block old = level.block(x, y, z);
        if (!level.setBlock(x, y, z, block)) return false;
        self->changed(x, y, z, old);
        return true;
    };
    host.frameSignal = [&](int x, int y, int z, int face) { return std::array<int, 3>{x, y, z} == framePos && face == frameFace ? signal : -1; };
    Redstone redstone(level, host, 5);
    self = &redstone;
    const auto put = [&](int x, int y, int z, const char* text) { host.setBlock(x, y, z, blocks.parse(text).value_or(Block::Air)); };
    const auto get = [&](int x, int y, int z, const char* property) { return std::string(blocks.get(level.block(x, y, z), property)); };
    // The comparator at (7, 61, 4) takes its input from the west (facing=west), through the stone, from the frame beyond it; dust after it.
    put(6, 61, 4, "stone");
    put(7, 61, 4, "comparator[facing=west,mode=compare,powered=false]");
    put(8, 61, 4, "redstone_wire");
    const auto settle = [&] {
        redstone.blockChanged(framePos[0], framePos[1], framePos[2]);  // (what the session does when a frame changes)
        for (int i = 0; i < 4; ++i) redstone.tick();
    };
    settle();
    check(get(7, 61, 4, "powered") == "false", __LINE__);  // an empty frame: 0
    signal = 3;  // an item turned twice
    settle();
    check(get(7, 61, 4, "powered") == "true" && get(8, 61, 4, "power") == "3", __LINE__);
    signal = 8;
    settle();
    check(get(8, 61, 4, "power") == "8", __LINE__);
    frameFace = 4;  // a frame in that cell looking another way does not count
    settle();
    check(get(7, 61, 4, "powered") == "false", __LINE__);
    return failures;
}

// A piston in a server's world (Redstone::beClient): the server's word makes it push and draw back, unpowered as it is here, and nothing
// beside it answers: the dust over the pushed block stays until the server says it fell.
int testClientPiston(const BlockRegistry& blocks) {
    int failures = 0;
    const auto check = [&](bool ok, int line) {
        if (!ok) std::cerr << __FILE__ << ':' << line << ": CHECK failed\n", ++failures;
    };
    Level level;
    level.putChunk({0, 0}, std::make_shared<Chunk>());
    Redstone* self = nullptr;
    Redstone::Host host;
    host.setBlock = [&](int x, int y, int z, Block block) {
        const Block old = level.block(x, y, z);
        if (!level.setBlock(x, y, z, block)) return false;
        self->changed(x, y, z, old);
        return true;
    };
    Redstone redstone(level, host, 5);
    self = &redstone;
    redstone.beClient();
    const auto put = [&](int x, int y, int z, const char* text) { host.setBlock(x, y, z, blocks.parse(text).value_or(Block::Air)); };
    const auto name = [&](int x, int y, int z) { return blocks.type(level.block(x, y, z)).name; };
    put(4, 61, 4, "sticky_piston[facing=east,extended=false]");
    put(5, 61, 4, "stone");
    put(5, 62, 4, "redstone_wire");
    put(6, 60, 4, "redstone_lamp[lit=false]");
    put(6, 60, 5, "redstone_block");
    redstone.pistonEvent(4, 61, 4, 0);
    for (int i = 0; i < 5; ++i) redstone.tick();
    check(name(5, 61, 4) == "piston_head" && name(6, 61, 4) == "stone" && blocks.get(level.block(4, 61, 4), "extended") == "true", __LINE__);
    check(name(5, 62, 4) == "redstone_wire" && blocks.get(level.block(6, 60, 4), "lit") == "false", __LINE__);
    redstone.pistonEvent(4, 61, 4, 1);
    for (int i = 0; i < 5; ++i) redstone.tick();
    check(name(4, 61, 4) == "sticky_piston" && name(5, 61, 4) == "stone" && blocks.isAir(level.block(6, 61, 4)), __LINE__);
    return failures;
}
