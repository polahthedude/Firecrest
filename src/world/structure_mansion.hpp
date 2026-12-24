#pragma once

// Woodland mansions.

#include "structure_templates.hpp"

namespace falcon::sdetail {

bool mansionStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                      StructureContext& context, StructureStart& start, std::array<int, 3>& stub);
void mansionAfterPlace(const PieceWorld& w, const StructureStart& start);

}  // namespace falcon::sdetail
