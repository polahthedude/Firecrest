#pragma once

#include "falcon/world/chunk.hpp"
#include "falcon/world/flat_settings.hpp"

#include <array>
#include <cstdint>

namespace falcon {

enum class TerrainStyle {
    Flat,       // Superflat: its layers (FlatSettings)
    Hills,      // seeded noise hills, a sea at y 62, sand beaches
    Amplified,  // the same with much taller hills
};

// Makes the blocks of a chunk from the world seed, the same way every time. The "Hills" terrain is this client's
// own simple generator (fractal noise, no caves, trees or biomes): it is NOT the game's world generator, so a
// seed does not give the world it gives in the reference game.
class TerrainGenerator {
public:
    // `flat`: a Superflat world's layers (null: the classic ones); `biomes`: the one grid all its chunks share.
    TerrainGenerator(std::int64_t seed, TerrainStyle style, const FlatSettings* flat = nullptr, std::shared_ptr<const BiomeGrid> biomes = nullptr);

    [[nodiscard]] std::shared_ptr<Chunk> generate(int chunkX, int chunkZ) const;
    // The height of the highest solid block of a column (the top of the grass), without making the chunk.
    [[nodiscard]] int surfaceHeight(int x, int z) const;
    // Where a new player stands: the middle of a block column on dry land close to the origin.
    struct Spawn {
        double x;
        double y;
        double z;
    };
    [[nodiscard]] Spawn findSpawn() const;

    static constexpr int kSeaLevel = 63;  // water fills up to y = 62
    static constexpr int kFlatSurface = -61;

private:
    [[nodiscard]] double noise(double x, double z) const;  // 2D gradient noise, about -1..1

    TerrainStyle style_;
    std::vector<std::pair<Block, int>> layers_;  // Superflat's, from the bottom: a block and how many of it
    int flatTop_ = kFlatSurface;                 // the highest that is not air
    bool platform_ = false;                      // The Void: a stone floor of 33 x 33 to start on
    std::shared_ptr<const BiomeGrid> flatBiomes_;
    std::array<std::uint8_t, 512> perm_{};
};

}  // namespace falcon
