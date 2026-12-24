#pragma once

// Strongholds and their concentric rings.

#include "structures_internal.hpp"

#include <functional>

namespace falcon::sdetail {

// ChunkGeneratorStructureState.generateRingPositions, in two halves: where a concentric_rings set's chunks are drawn (cheap), and the chunk each
// is moved to, a preferred biome within 112 blocks (a search of 3249 biomes: ~150 ms on the Wii).
void drawRings(std::int64_t seed, int distance, int spread, int count, std::deque<StructureSystem::Impl::Set::Ring>& out);
[[nodiscard]] std::pair<int, int> settleRing(const StructureSystem::Impl::Set::Ring& ring, const std::vector<bool>& preferred, const std::function<BiomeId(int, int, int)>& noiseBiome);

bool strongholdStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                         StructureContext& context, StructureStart& start, std::array<int, 3>& stub);

}  // namespace falcon::sdetail
