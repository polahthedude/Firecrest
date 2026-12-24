#pragma once

// Ocean monuments.

#include "structures_internal.hpp"

namespace falcon::sdetail {

// OceanMonumentPieces.RoomDefinition.
struct MonumentRoom {
    int index = 0;
    std::array<int, 6> conn{-1, -1, -1, -1, -1, -1};  // the room each way (down, up, north, south, west, east), -1 none
    std::array<bool, 6> open{};
    bool claimed = false, source = false;
    int scan = 0;
};
struct MonumentChild {
    enum class Kind { Entry, Core, DoubleX, DoubleXY, DoubleY, DoubleYZ, DoubleZ, Simple, SimpleTop, Wing, Penthouse } kind = Kind::Simple;
    Frame frame;
    int room = 0;
    int design = 0;  // Simple: 0-2; Wing: 0 or 1
};

class MonumentPiece : public LegacyPiece {
public:
    std::vector<MonumentRoom> rooms;
    std::vector<MonumentChild> children;
    void build(LegacyRandomSource& random, int west, int north, int direction);
    [[nodiscard]] const char* id() const override { return "minecraft:omb"; }
    void postProcess(const PieceWorld& w) const override;
};

bool monumentStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                       StructureContext& context, StructureStart& start, std::array<int, 3>& stub);

}  // namespace falcon::sdetail
