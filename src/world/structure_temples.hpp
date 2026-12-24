#pragma once

// Jungle temples, desert pyramids and swamp huts.

#include "structures_internal.hpp"

namespace falcon::sdetail {

// ScatteredFeaturePiece: a box that settles onto the ground when it is first placed.
class ScatteredPiece : public LegacyPiece {
protected:
    [[nodiscard]] Frame settled(const PieceWorld& w, int offset, bool lowest) const;
    static void fillColumnDown(const PieceWorld& w, const Frame& f, Block state, int x, int y, int z);
    static bool createDispenser(const PieceWorld& w, const Frame& f, int x, int y, int z, int facing);
};

class JungleTemplePiece : public ScatteredPiece {
public:
    [[nodiscard]] const char* id() const override { return "minecraft:tejp"; }
    void postProcess(const PieceWorld& w) const override;
};
class DesertPyramidPiece : public ScatteredPiece {
public:
    [[nodiscard]] const char* id() const override { return "minecraft:tedp"; }
    void postProcess(const PieceWorld& w) const override;
};
class SwampHutPiece : public ScatteredPiece {
public:
    [[nodiscard]] const char* id() const override { return "minecraft:tesh"; }
    void postProcess(const PieceWorld& w) const override;
};

// The starts of desert pyramids, jungle temples and swamp huts: false for another kind or a chunk they cannot start in.
bool templeStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                     StructureContext& context, StructureStart& start, std::array<int, 3>& stub);

}  // namespace falcon::sdetail
