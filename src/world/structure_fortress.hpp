#pragma once

// Nether fortresses.

#include "structures_internal.hpp"

namespace falcon::sdetail {

bool fortressStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                       StructureContext& context, StructureStart& start, std::array<int, 3>& stub);

}  // namespace falcon::sdetail
