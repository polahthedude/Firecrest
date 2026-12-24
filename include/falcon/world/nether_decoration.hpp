#pragma once

// What the Nether and the End have on top of their generated terrain: Falcon's own approximation of the game's features for the two dimensions (like world/decoration.hpp is for the
// Overworld; the game's placed features are not ported). The Nether: glowstone hanging from the ceiling, quartz and gold ore in the rock, magma at the shore of the lava sea, fire and
// mushrooms on the floor, roots, fungi and vines in the two forests, and columns of basalt in the deltas. The End: the ten obsidian pillars round the main island, two of them in iron
// cages. Everything is decided from the seed and the chunk, so a chunk looks the same whenever it is made, and each chunk only writes inside itself.

#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace falcon {

// The ten pillars of the End: where each stands, how wide and how tall, and whether it is in a cage (EndSpikeFeature.SpikeCacheLoader).
struct EndSpike {
    int centerX = 0, centerZ = 0, radius = 2, height = 76;
    bool guarded = false;
};
[[nodiscard]] std::array<EndSpike, 10> endSpikes(std::int64_t seed);

// The exit portal in the middle of the End island (EndPodiumFeature): the bedrock dish, the ring-shaped frame, a torch on each side,
// the bedrock column in its middle, and (once `active`) the lit portal and the dragon egg. `blockAt` reads the world and `put` writes
// one block into it. Gives back the y of the frame's ring: the y of a frame that is already there (so opening the portal after the
// fight lights the dish that is made, instead of building a second one on top of its column), else the top of the ground in the column
// (0, *, 0). 0 if the registry has none of bedrock, end_stone or end_portal.
// (findEndExitPortal: the y of the ring of one that is there, 0 without; endExitPortalWhole: whether the one at `y` has all four sides, lit or not
// as `active` says.)
int findEndExitPortal(const BlockRegistry& registry, const std::function<Block(int, int, int)>& blockAt);
bool endExitPortalWhole(const BlockRegistry& registry, const std::function<Block(int, int, int)>& blockAt, int y, bool active);
int makeEndExitPortal(const BlockRegistry& registry, const std::function<Block(int, int, int)>& blockAt,
                      const std::function<void(int, int, int, Block)>& put, bool active, bool egg = true);

// The dragon's respawn (EnderDragonFight's DragonRespawnStage), a tick at a time: the four crystals on the exit portal beam to the
// middle, the dragon growls, the ten pillars are built again one every 40 ticks (the beam on each first), and after 100 ticks more the
// new dragon is there.
struct DragonRespawnStep {
    int beam = -2;     // where the four crystals' beams turn to: -2 as before, -1 high over the middle, 0..9 that pillar's top
    int rebuild = -1;  // the pillar to build again now
    bool growl = false, done = false;
};
class DragonRespawnClock {
public:
    DragonRespawnStep tick();

private:
    int stage_ = 0, time_ = 0;
};

// The ring of spots the dragon fight's gateways come from (EnderDragonFight): 20 on a circle of radius 96 at y 75, in the order the
// world seed shuffles them (Util.shuffle(0..20, new Random(seed))). The death numbered `used` (from 1) takes the list's last spot,
// the next death the one before it, and so on; the same seed always gives the same ring.
std::array<int, 3> endGatewayRingPos(std::int64_t seed, int used);

class NetherDecorator {
public:
    // `dimension` is 1 for the Nether and 2 for the End.
    NetherDecorator(const worldgen::OverworldGenerator& generator, const BlockRegistry& registry, std::int64_t seed, int dimension);
    void decorate(Chunk& chunk, int chunkX, int chunkZ, const worldgen::ChunkExtras& extras) const;

private:
    struct Blocks {
        Block air, netherrack, glowstone, quartzOre, goldOre, magma, fire, soulFire, brownMushroom, redMushroom, crimsonRoots, warpedRoots, crimsonFungus, warpedFungus, sprouts, crimsonStem,
            warpedStem, wartBlock, warpedWartBlock, shroomlight, weepingVines, twistingVines, basalt, crimsonNylium, warpedNylium, soulSand, soulSoil, lava, obsidian, bedrock, ironBars, endStone;
    };
    const worldgen::OverworldGenerator& generator_;
    const BlockRegistry& registry_;
    std::int64_t seed_;
    int dimension_;
    Blocks b_{};
    std::array<EndSpike, 10> spikes_{};
};

}  // namespace falcon
