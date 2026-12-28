#pragma once

// Jigsaw structures: template pools, their elements, the layout and the pool pieces.

#include "structure_templates.hpp"

namespace falcon::sdetail {

// A jigsaw block's name, pool or target: each text is kept once, for good (a village's pools name a few dozen, thousands of times over: 1 MB on the Wii).
class JigsawName {
public:
    JigsawName() {
        static const std::string* const empty = kept({});
        text_ = empty;
    }
    JigsawName(const std::string& text) : text_(kept(text)) {}
    JigsawName(const char* text) : text_(kept(text)) {}
    operator const std::string&() const { return *text_; }
    friend bool operator==(const JigsawName& a, const JigsawName& b) { return a.text_ == b.text_; }
    friend bool operator==(const JigsawName& a, const std::string& b) { return *a.text_ == b; }
    friend bool operator==(const JigsawName& a, const char* b) { return *a.text_ == b; }

private:
    static const std::string* kept(const std::string& text);
    const std::string* text_;
};

// A jigsaw block of a placed element (StructureTemplate.JigsawBlockInfo).
struct JigsawBlock {
    std::array<int, 3> pos{};
    int front = kNorth, top = kUp;
    bool rollable = false;
    bool named = true;  // (a feature element's one has no name and fits any target)
    JigsawName name, pool, target;
    int placementPriority = 0, selectionPriority = 0;
};

// StructurePoolElement: empty, single (or legacy single), feature, list.
struct PoolElement {
    enum class Kind { Empty, Single, Feature, List } kind = Kind::Empty;
    bool legacy = false, rigid = false;  // rigid: StructureTemplatePool.Projection.RIGID, else terrain matching
    std::string location;
    std::shared_ptr<const StructureTemplate> tmpl;  // (the Wii lets go of it once loaded: placing asks the template cache again)
    std::array<int, 3> tmplSize{};                    // a single element's template's size
    std::shared_ptr<const ProcessorList> processors;
    int waterlogOverride = -1;  // override_liquid_settings: 1 apply, 0 ignore, -1 the structure's
    // corner_constraint: the piece only goes where enough corners of its box have a density in range (CornerConstraint.test).
    struct Corners {
        float min = 0, max = 0;
        int padding = 0, checked = 3 /* 1 bottom, 2 top, 3 all */, required = 1, atMost = 8;
    };
    std::vector<Corners> corners;
    std::string feature;
    std::vector<std::shared_ptr<const PoolElement>> elements;
    std::vector<std::array<std::vector<JigsawBlock>, 4>> jigsawsAt;  // a single element: per palette and rotation, its jigsaw blocks placed at 0, 0, 0 (worked out once)

    [[nodiscard]] std::array<int, 3> size(int rotation) const;
    [[nodiscard]] BoundingBox box(const std::array<int, 3>& position, int rotation) const;
    [[nodiscard]] std::vector<JigsawBlock> shuffledJigsaws(const StructureSystem::Impl& s, const std::array<int, 3>& position, int rotation, LegacyRandomSource& r) const;
};

// StructureTemplatePool: its elements repeated by weight, its fallback, its tallest element.
struct Pool {
    std::vector<std::shared_ptr<const PoolElement>> templates;
    std::string fallback = "minecraft:empty";
    int maxSize = 0;
};
[[nodiscard]] std::shared_ptr<const Pool> poolNamed(const StructureSystem::Impl& s, const std::string& name);

// JigsawJunction: where a piece meets another (what the beardifier smooths the terrain round).
struct Junction {
    int x = 0, groundY = 0, z = 0, deltaY = 0;
    bool rigid = false;  // the other side's projection
};

// PoolElementStructurePiece.
class PoolPiece : public LegacyPiece {
public:
    std::shared_ptr<const PoolElement> element;
    std::array<int, 3> position{};
    int rotation = 0, groundLevelDelta = 1;
    bool waterlogging = true;
    bool keepJigsaws = false;
    std::vector<Junction> junctions;
    [[nodiscard]] const char* id() const override { return "minecraft:jigsaw"; }
    void postProcess(const PieceWorld& w) const override;
};

// The start of a jigsaw structure: false when it cannot start in that chunk.
bool jigsawStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                     StructureContext& context, StructureStart& start, std::array<int, 3>& stub, const std::array<int, 3>* at = nullptr);  // `at`: from that very block (/place jigsaw)

}  // namespace falcon::sdetail
