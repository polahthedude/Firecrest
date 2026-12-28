#pragma once

// What the structure files share: the registry (StructureSystem::Impl), the piece frame and the helpers.

#include "falcon/assets/nbt.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/features.hpp"
#include "falcon/world/structures.hpp"

#include <algorithm>
#include <array>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include <filesystem>

#include "falcon/worldgen/json_tree.hpp"

namespace falcon {

using worldgen::BiomeId;
using worldgen::LegacyRandomSource;

namespace sdetail {


inline std::string stripNs(const std::string& s) { return s.rfind("minecraft:", 0) == 0 ? s.substr(10) : s; }

// Direction indices as Direction.values(): down, up, north, south, west, east (opposite: d ^ 1).
enum Dir : int { kDown = 0, kUp = 1, kNorth = 2, kSouth = 3, kWest = 4, kEast = 5 };
constexpr int kStep[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
constexpr int kHorizontalDirs[4] = {kNorth, kEast, kSouth, kWest};  // Direction.Plane.HORIZONTAL
inline const char* dirName(int d) {
    static const char* const kNames[6] = {"down", "up", "north", "south", "west", "east"};
    return kNames[d];
}
inline int clockwise(int d) { return d == kNorth ? kEast : d == kEast ? kSouth : d == kSouth ? kWest : kNorth; }

// WorldgenRandom over the legacy source: the seeds structure starts use.
inline void setLargeFeatureSeed(LegacyRandomSource& r, std::int64_t seed, int x, int z) {
    r.setSeed(seed);
    const std::uint64_t a = static_cast<std::uint64_t>(r.nextLong()), b = static_cast<std::uint64_t>(r.nextLong());
    r.setSeed(static_cast<std::int64_t>((static_cast<std::uint64_t>(static_cast<std::int64_t>(x)) * a) ^ (static_cast<std::uint64_t>(static_cast<std::int64_t>(z)) * b) ^
                                        static_cast<std::uint64_t>(seed)));
}
inline void setLargeFeatureWithSalt(LegacyRandomSource& r, std::int64_t seed, int x, int z, int salt) {
    r.setSeed(static_cast<std::int64_t>(static_cast<std::uint64_t>(static_cast<std::int64_t>(x)) * 341873128712ull +
                                        static_cast<std::uint64_t>(static_cast<std::int64_t>(z)) * 132897987541ull + static_cast<std::uint64_t>(seed) +
                                        static_cast<std::uint64_t>(static_cast<std::int64_t>(salt))));
}

inline int floorDiv(int a, int b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0)) ? 1 : 0); }


}  // namespace sdetail
using namespace sdetail;

// Mth.getSeed(BlockPos): the seed of the position-seeded randoms templates use.
inline std::int64_t positionSeed(int x, int y, int z) { return worldgen::mthGetSeed(x, y, z); }

// A structure template (StructureTemplate): its size, and per palette its blocks in the game's order (full blocks, then the rest,
// then block entities, each by y, x, z).
// 8 bytes: a village's or trial chamber's pools load hundreds of templates (~600K blocks), so the block entities sit apart.
struct TemplateBlock {
    std::array<std::uint8_t, 3> pos{};  // (a template is 48 blocks a side at most)
    Block state = Block::Air;
    [[nodiscard]] std::array<int, 3> at() const { return {pos[0], pos[1], pos[2]}; }
};
// A template's block entity: kept as the file's bytes and read when asked for (as a tree it is ~5 times that, over 1 MB for the templates the Wii keeps).
struct TemplateNbt {
    std::shared_ptr<const std::vector<unsigned char>> bytes;  // null: none
    [[nodiscard]] std::shared_ptr<const NbtTag> read() const {
        auto tag = bytes ? parseNbt(*bytes) : std::nullopt;
        return tag ? std::make_shared<const NbtTag>(std::move(*tag)) : nullptr;
    }
};
struct TemplateEntity {
    std::array<int, 3> pos{};
    std::shared_ptr<const NbtTag> nbt;
};
struct StructureTemplate {
    std::array<int, 3> size{};
    std::vector<std::vector<TemplateBlock>> palettes;
    // Per palette: the block entities. They are the last blocks of the palette (the game's order puts them last), so block i has
    // nbts[p][i - (palettes[p].size() - nbts[p].size())] when it is past that point.
    std::vector<std::vector<TemplateNbt>> nbts;
    std::vector<std::vector<std::uint32_t>> jigsaws;  // per palette: where its jigsaw blocks are in it, in order (the jigsaw layout reads only those)
    std::vector<TemplateEntity> entities;  // the template's entities: the block they stand in and their NBT (a village's villagers and animals)
    [[nodiscard]] std::shared_ptr<const NbtTag> nbtOf(std::size_t palette, std::size_t index) const {
        const std::size_t first = palettes[palette].size() - nbts[palette].size();
        return index >= first ? nbts[palette][index - first].read() : nullptr;
    }
};

// StructureProcessor (the kinds the game's data and its structures use).
struct RuleTestDef {  // RuleTest
    enum class Kind { True, Block, State, Tag, RandomBlock, RandomState } kind = Kind::True;
    int block = -1;
    Block state = Block::Air;
    std::shared_ptr<const std::vector<bool>> tag;  // by block index
    float probability = 1.0f;
};
struct PosRuleDef {  // PosRuleTest
    enum class Kind { Always, Linear, AxisLinear } kind = Kind::Always;
    float minChance = 0, maxChance = 0;
    int minDist = 0, maxDist = 0, axis = 1;
};
struct ProcessorRule {
    RuleTestDef input, location;
    PosRuleDef position;
    Block output = Block::Air;
    bool appendLoot = false;  // block_entity_modifier append_loot: a loot seed
    std::string lootTable;    // its loot_table ("archaeology/trail_ruins_common")
    bool clearData = false;   // block_entity_modifier clear: what the file says of the block is dropped
    std::shared_ptr<const NbtTag> append;  // block_entity_modifier append_static: this goes over it (a spawner's mob)
};
struct Processor {
    enum class Kind { Nop, BlockIgnore, BlockRot, Gravity, Rule, Protected, Capped, JigsawReplacement, BlockAge, LavaSubmerged, BlackstoneReplace } kind = Kind::Nop;
    std::vector<int> ignore;                       // BlockIgnore: blocks
    std::shared_ptr<const std::vector<bool>> set;  // BlockRot: rottable (null: all); Protected: the protected blocks
    float integrity = 1.0f;                        // BlockRot; BlockAge: mossiness
    bool oceanFloor = false;                       // Gravity: the heightmap (else WORLD_SURFACE_WG)
    int offset = 0;                                // Gravity
    std::vector<ProcessorRule> rules;              // Rule
    std::shared_ptr<const Processor> delegate;     // Capped
    int limitMin = 0, limitMax = 0;                // Capped: a uniform limit
};
using ProcessorList = std::vector<std::shared_ptr<const Processor>>;

namespace sdetail {
struct Pool;
}

// JigsawStructure's configuration.
struct JigsawHeight {  // its start height: constant (kind 0) or uniform (kind 1)
    int kind = 0, lo = 0, hi = 0;
};
struct JigsawDef {
    std::string startPool, startJigsaw;
    int maxDepth = 0, maxHorizontal = 80, maxVertical = 4064;
    JigsawHeight startHeight;
    bool useExpansionHack = false, waterlogging = true;
    bool keepJigsaws = false;  // (a jigsaw block's Generate: the pieces keep theirs)
    int projectTo = -1;  // -1 none, 0 WORLD_SURFACE_WG, 1 OCEAN_FLOOR_WG
    int paddingBottom = 0, paddingTop = 0;
    worldgen::JsonValue aliases;  // pool_aliases
};

// RuinedPortalStructure.Setup.
struct PortalSetup {
    int placement = 0;  // 0 on land surface, 1 partly buried, 2 on ocean floor, 3 in mountain, 4 underground, 5 in nether
    float airPocket = 0, mossiness = 0, weight = 0;
    bool overgrown = false, vines = false, canBeCold = false, blackstone = false;
};

// MineshaftStructure.Type: its wood, and the blocks its pieces never replace.
struct MineshaftWood {
    Block log, planks, fence;
    std::vector<int> keep;
};

// ---------------------------------------------------------------------------------------------------------------
// The registry

struct StructureSystem::Impl {
    enum class Kind { Unsupported, Mineshaft, BuriedTreasure, Shipwreck, Igloo, OceanRuin, RuinedPortal, Jigsaw, JungleTemple, DesertPyramid, SwampHut, Monument, Mansion, Stronghold, Fortress, NetherFossil, EndCity };
    struct Structure {
        std::string name;
        std::string type;
        Kind kind = Kind::Unsupported;
        std::vector<bool> biomes;  // by biome id
        int step = 4;
        bool mesa = false;     // mineshaft
        bool beached = false;  // shipwreck
        bool warm = false;     // ocean ruin
        float largeProbability = 0, clusterProbability = 0;
        std::vector<PortalSetup> portalSetups;  // ruined portal
        std::shared_ptr<const JigsawDef> jigsaw;
        std::array<std::pair<int, int>, 2> height{};  // nether fossil: uniform between two anchors (0 absolute, 1 above bottom, 2 below top; value)
        int terrain = 0;  // terrain_adaptation: 0 none, 1 bury, 2 beard_thin, 3 beard_box, 4 encapsulate
    };
    struct Set {
        std::string name;
        std::vector<std::pair<int, int>> structures;  // structure, weight
        enum class Placement { Unsupported, RandomSpread, ConcentricRings } placement = Placement::Unsupported;
        int spacing = 1, separation = 0, salt = 0;
        bool triangular = false;
        float frequency = 1.0f;
        int reduction = 0;  // 0 default, 1-3 legacy_type_1-3
        int exclusionSet = -1, exclusionRange = 0;
        std::array<int, 3> locateOffset{};  // StructurePlacement.locateOffset
        bool possible = true;  // some structure of it can be in the dimension's biomes (ChunkGeneratorStructureState.possibleStructureSets)
        int distance = 0, spread = 0, count = 0;  // concentric_rings
        std::vector<bool> preferred;
        struct Ring {  // one structure of the rings: the chunk drawn for it, and the one its biome search moves it to (at most 7 chunks off)
            int x = 0, z = 0;
            std::int64_t searchSeed = 0;
            std::once_flag once;
            std::pair<int, int> chunk;
        };
        struct Rings {
            std::once_flag once;
            std::deque<Ring> drawn;
        };
        std::shared_ptr<Rings> rings = std::make_shared<Rings>();  // worked out on first use (ChunkGeneratorStructureState.getRingPositionsFor)
    };

    const BlockRegistry* registry = nullptr;
    const worldgen::BiomeRegistry* biomes = nullptr;
    const BlockSupport* support = nullptr;  // (null: templates' fences and stairs stay as saved)
    std::int64_t seed = 0;
    std::vector<Structure> structures;  // by name (the game's registry order)
    std::vector<Set> sets;              // by name
    std::vector<std::vector<int>> byStep;
    std::vector<std::uint8_t> faceFull;  // by state: bit d when the collision shape covers face d
    std::vector<bool> mineshaftBlockingSet;  // biomes of #mineshaft_blocking
    std::vector<bool> monumentSurrounding;   // biomes of #required_ocean_monument_surrounding
    std::unique_ptr<MineshaftWood> normalWood, mesaWood;
    // ---- templates ----
    const BlockTags* tags = nullptr;
    std::filesystem::path dataDir;
    // By state, from the launcher's table (structure-blocks.json): one for every dimension's structures (each reading the 1.4 MB file again
    // ran the Wii out of memory on the way to the Nether).
    struct StateTables {
        const void* registry = nullptr;
        std::vector<std::array<std::uint16_t, 3>> rotate;  // clockwise 90, 180, counterclockwise 90
        std::vector<std::array<std::uint16_t, 2>> mirror;  // left-right, front-back
        std::vector<bool> fullBlock, lootContainer;
    };
    std::shared_ptr<const StateTables> tables = std::make_shared<const StateTables>();
    mutable std::mutex templateMutex;
    mutable std::filesystem::path worldTemplates;  // (StructureSystem::useWorldTemplates)
    struct KeptTemplate {
        std::shared_ptr<const StructureTemplate> tmpl;
        std::size_t bytes = 0;
        std::list<std::string>::iterator use;  // its place in templateUse
    };
    mutable std::map<std::string, KeptTemplate> templates;
    mutable std::list<std::string> templateUse;  // least recently asked for first
    mutable std::size_t templateBytes = 0;
    mutable std::map<std::string, std::shared_ptr<const ProcessorList>> processorLists;
    mutable std::mutex poolMutex;
    mutable std::map<std::string, std::shared_ptr<const sdetail::Pool>> pools;
    // data/<ns>/structure/<path>.nbt ("minecraft:shipwreck/with_mast"); an empty template when it is missing.
    [[nodiscard]] std::shared_ptr<const StructureTemplate> templateNamed(const std::string& name) const;
    // A processor list by name ("minecraft:mossify_10_percent") or given inline.
    [[nodiscard]] std::shared_ptr<const ProcessorList> processors(const worldgen::JsonValue* v) const;
    [[nodiscard]] std::shared_ptr<const std::vector<bool>> blockSet(const std::string& text) const;  // "#tag", "name" or a list
    [[nodiscard]] bool waterSource(Block b) const {
        const StateInfo& i = registry->state(b);
        return i.has(kStateWater) && (registry->type(b).name != "water" || i.fluidLevel == 0);
    }

    // ---- blocks ----
    [[nodiscard]] Block block(const std::string& text) const { return registry->parse(text).value_or(Block::Air); }
    [[nodiscard]] int blockIndex(const char* name) const { return registry->findBlock(name).value_or(-1); }
    [[nodiscard]] bool isAir(Block b) const { return registry->isAir(b); }
    [[nodiscard]] bool isLiquid(Block b) const { return registry->state(b).has(kStateLiquid); }
    [[nodiscard]] bool fullFace(Block b, int d) const { return ((faceFull[stateId(b)] >> d) & 1) != 0; }
    [[nodiscard]] bool solidRender(Block b) const { return registry->state(b).has(kStateOpaqueCube); }
    [[nodiscard]] const std::string& nameOf(Block b) const { return registry->type(b).name; }
    [[nodiscard]] Block rotated(Block b, int rotation) const { return rotation == 0 || stateId(b) >= tables->rotate.size() ? b : static_cast<Block>(tables->rotate[stateId(b)][rotation - 1]); }
    [[nodiscard]] Block mirrored(Block b, int m) const { return m == 0 || stateId(b) >= tables->mirror.size() ? b : static_cast<Block>(tables->mirror[stateId(b)][m - 1]); }

    // ---- placement ----
    [[nodiscard]] bool placedBySpread(const Set& set, int x, int z) const { return potentialChunk(set, x, z) == std::pair{x, z}; }
    // RandomSpreadStructurePlacement.getPotentialStructureChunk: the chunk the grid cell holding chunk (x, z) puts its start in.
    [[nodiscard]] std::pair<int, int> potentialChunk(const Set& set, int x, int z) const {
        LegacyRandomSource r(0);
        const int gx = floorDiv(x, set.spacing), gz = floorDiv(z, set.spacing);
        setLargeFeatureWithSalt(r, seed, gx, gz, set.salt);
        const int limit = set.spacing - set.separation;
        const auto spread = [&] {
            if (!set.triangular) return r.nextInt(limit);
            const int a = r.nextInt(limit);
            return (a + r.nextInt(limit)) / 2;
        };
        const int sx = spread();
        const int sz = spread();
        return {gx * set.spacing + sx, gz * set.spacing + sz};
    }
    // The start a set makes in a chunk it places one in (the weighted choice among its structures), if any.
    std::unique_ptr<StructureStart> startOfSet(const Set& set, int chunkX, int chunkZ, StructureContext& context) const;
    [[nodiscard]] bool reduced(const Set& set, int x, int z) const {  // StructurePlacement.FrequencyReductionMethod: true when the chunk is kept
        LegacyRandomSource r(0);
        switch (set.reduction) {
            case 1: {
                const int cx = x >> 4, cz = z >> 4;
                r.setSeed(static_cast<std::int64_t>(cx ^ (cz << 4)) ^ seed);
                (void)r.nextInt();
                return r.nextInt(static_cast<int>(1.0f / set.frequency)) == 0;
            }
            case 2:
                setLargeFeatureWithSalt(r, seed, x, z, 10387320);
                return r.nextFloat() < set.frequency;
            case 3:
                setLargeFeatureSeed(r, seed, x, z);
                return r.nextDouble() < static_cast<double>(set.frequency);
            default:
                setLargeFeatureWithSalt(r, seed, set.salt, x, z);  // (the game passes the salt as x here)
                return r.nextFloat() < set.frequency;
        }
    }
    [[nodiscard]] bool inRings(const Set& set, int x, int z, StructureContext& context) const;
    [[nodiscard]] std::deque<Set::Ring>& ringsOf(const Set& set) const;
    [[nodiscard]] std::pair<int, int> ringChunk(const Set& set, Set::Ring& ring, StructureContext& context) const;  // (searches its biomes the first time)
    [[nodiscard]] bool isStructureChunk(const Set& set, int x, int z, StructureContext& context) const {
        if (set.placement == Set::Placement::ConcentricRings ? !inRings(set, x, z, context)
                                                             : set.placement != Set::Placement::RandomSpread || !placedBySpread(set, x, z)) {
            return false;
        }
        if (set.frequency < 1.0f && !reduced(set, x, z)) return false;
        if (set.exclusionSet >= 0) {  // StructurePlacement.ExclusionZone
            const Set& other = sets[static_cast<std::size_t>(set.exclusionSet)];
            if (!other.possible) return true;
            for (int tx = x - set.exclusionRange; tx <= x + set.exclusionRange; ++tx) {
                for (int tz = z - set.exclusionRange; tz <= z + set.exclusionRange; ++tz) {
                    if (isStructureChunk(other, tx, tz, context)) return false;
                }
            }
        }
        return true;
    }

    std::unique_ptr<StructureStart> generate(int structure, int chunkX, int chunkZ, StructureContext& context) const;
    std::filesystem::path tagDir;  // data/minecraft/tags/worldgen/structure
};


namespace sdetail {
using Impl = StructureSystem::Impl;


using Impl = StructureSystem::Impl;

// What a piece's postProcess sees: the decoration region, clipped to the chunk being decorated.
struct PieceWorld {
    const Impl& s;
    DecorationRegion& region;
    WorldgenRandom& random;
    BoundingBox chunkBox;
    const std::function<BiomeId(int, int, int)>& biomeAt;
    std::array<int, 3> reference{};  // StructureStart.placeInChunk's: the first piece's box, middle x and z, bottom y
    // a placed feature by name, with the piece's random (feature pool elements); may be null
    const std::function<bool(const std::string&, WorldgenRandom&, int, int, int)>* placeFeature = nullptr;
    [[nodiscard]] Block get(int x, int y, int z) const { return region.get(x, y, z); }
    void set(int x, int y, int z, Block b) const { region.set(x, y, z, b); }
    [[nodiscard]] bool faceSturdy(int x, int y, int z, int d) const { return s.fullFace(get(x, y, z), d); }
    // RandomizableContainer.setBlockEntityLootTable: the loot seed, and the table the game fills the container from.
    void lootSeed(int x, int y, int z, const char* table) const {
        (void)random.nextLong();
        region.addLoot(x, y, z, table);
    }
};

// StructurePiece's coordinate frame: piece coordinates turned by the orientation into world ones.
struct Frame {
    BoundingBox box;
    int orientation = -1;  // a horizontal Dir, or -1
    int mirror = 0;        // 0 none, 1 left-right, 2 front-back
    int rotation = 0;      // 0 none, 1 clockwise 90, 2 180, 3 counterclockwise 90
    std::vector<int> keep;  // blocks placeBlock leaves (StructurePiece.canBeReplaced)

    static Frame make(const BoundingBox& box, int orientation) {
        Frame f;
        f.box = box;
        f.orientation = orientation;
        if (orientation == kSouth) f.mirror = 1;
        else if (orientation == kWest) f.mirror = 1, f.rotation = 1;
        else if (orientation == kEast) f.rotation = 1;
        return f;
    }
    [[nodiscard]] int wx(int x, int z) const {
        switch (orientation) {
            case kNorth:
            case kSouth: return box.minX + x;
            case kWest: return box.maxX - z;
            case kEast: return box.minX + z;
            default: return x;
        }
    }
    [[nodiscard]] int wy(int y) const { return orientation < 0 ? y : y + box.minY; }
    [[nodiscard]] int wz(int x, int z) const {
        switch (orientation) {
            case kNorth: return box.maxZ - z;
            case kSouth: return box.minZ + z;
            case kWest:
            case kEast: return box.minZ + x;
            default: return z;
        }
    }
    bool place(const PieceWorld& w, Block state, int x, int y, int z) const {
        const int px = wx(x, z), py = wy(y), pz = wz(x, z);
        if (!w.chunkBox.isInside(px, py, pz)) return false;
        if (!keep.empty()) {
            const int current = static_cast<int>(w.s.registry->state(w.get(px, py, pz)).block);
            if (std::find(keep.begin(), keep.end(), current) != keep.end()) return false;
        }
        if (mirror != 0) state = w.s.mirrored(state, mirror);
        if (rotation != 0) state = w.s.rotated(state, rotation);
        w.set(px, py, pz, state);
        return true;
    }
    // StructurePiece.fillColumnDown: `state` from (x, y, z) down through air, fluids and the like.
    void fillColumnDown(const PieceWorld& w, Block state, int x, int y, int z) const {
        const int px = wx(x, z), pz = wz(x, z);
        int py = wy(y);
        if (!w.chunkBox.isInside(px, py, pz)) return;
        for (;;) {
            const Block b = w.get(px, py, pz);
            const std::string& n = w.s.nameOf(b);
            const bool replaceable = w.s.isAir(b) || w.s.isLiquid(b) || n == "glow_lichen" || n == "seagrass" || n == "tall_seagrass";
            if (!replaceable || py <= kMinY + 1) break;
            w.set(px, py, pz, state);
            --py;
        }
    }
    [[nodiscard]] Block get(const PieceWorld& w, int x, int y, int z) const {
        const int px = wx(x, z), py = wy(y), pz = wz(x, z);
        return w.chunkBox.isInside(px, py, pz) ? w.get(px, py, pz) : Block::Air;
    }
    [[nodiscard]] bool isInterior(const PieceWorld& w, int x, int y, int z) const {
        const int px = wx(x, z), py = wy(y + 1), pz = wz(x, z);
        return w.chunkBox.isInside(px, py, pz) && py < w.region.storedHeight(Heightmap::OceanFloorWG, px, pz);
    }
    void box3(const PieceWorld& w, int x0, int y0, int z0, int x1, int y1, int z1, Block edge, Block fill, bool skipAir) const {
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                for (int z = z0; z <= z1; ++z) {
                    if (skipAir && w.s.isAir(get(w, x, y, z))) continue;
                    const bool inner = y != y0 && y != y1 && x != x0 && x != x1 && z != z0 && z != z1;
                    place(w, inner ? fill : edge, x, y, z);
                }
            }
        }
    }
    void maybeBox(const PieceWorld& w, float chance, int x0, int y0, int z0, int x1, int y1, int z1, Block edge, Block fill, bool skipAir, bool inside) const;
    void maybeBlock(const PieceWorld& w, float chance, int x, int y, int z, Block b) const;
    void upperHalfSphere(const PieceWorld& w, int x0, int y0, int z0, int x1, int y1, int z1, Block fill, bool skipAir) const {
        const float dx = static_cast<float>(x1 - x0 + 1), dy = static_cast<float>(y1 - y0 + 1), dz = static_cast<float>(z1 - z0 + 1);
        const float cx = static_cast<float>(x0) + dx / 2.0f, cz = static_cast<float>(z0) + dz / 2.0f;
        for (int y = y0; y <= y1; ++y) {
            const float ny = static_cast<float>(y - y0) / dy;
            for (int x = x0; x <= x1; ++x) {
                const float nx = (static_cast<float>(x) - cx) / (dx * 0.5f);
                for (int z = z0; z <= z1; ++z) {
                    const float nz = (static_cast<float>(z) - cz) / (dz * 0.5f);
                    if (skipAir && w.s.isAir(get(w, x, y, z))) continue;
                    if (nx * nx + ny * ny + nz * nz <= 1.05f) place(w, fill, x, y, z);
                }
            }
        }
    }
};

inline void Frame::maybeBox(const PieceWorld& w, float chance, int x0, int y0, int z0, int x1, int y1, int z1, Block edge, Block fill, bool skipAir, bool inside) const {
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            for (int z = z0; z <= z1; ++z) {
                if (w.random.nextFloat() > chance) continue;
                if (skipAir && w.s.isAir(get(w, x, y, z))) continue;
                if (inside && !isInterior(w, x, y, z)) continue;
                const bool inner = y != y0 && y != y1 && x != x0 && x != x1 && z != z0 && z != z1;
                place(w, inner ? fill : edge, x, y, z);
            }
        }
    }
}
inline void Frame::maybeBlock(const PieceWorld& w, float chance, int x, int y, int z, Block b) const {
    if (w.random.nextFloat() < chance) place(w, b, x, y, z);
}

// A piece of a hand-coded structure (StructurePiece): its frame, and what it places in a chunk.
class LegacyPiece : public StructurePiece {
public:
    Frame frame;
    int depth = 0;
    virtual void postProcess(const PieceWorld& w) const = 0;
};

// StructurePiece.createChest at a world position: a chest facing away from the wall it stands against, with its loot seed.
inline bool createChest(const PieceWorld& w, int x, int y, int z, const char* table) {
    const int chestBlock = w.s.blockIndex("chest");
    if (!w.chunkBox.isInside(x, y, z) || static_cast<int>(w.s.registry->state(w.get(x, y, z)).block) == chestBlock) return false;
    Block state = w.s.block("chest");
    // StructurePiece.reorient
    int solidSide = -1;
    bool chestBeside = false;
    for (const int d : kHorizontalDirs) {
        const Block b = w.get(x + kStep[d][0], y, z + kStep[d][2]);
        if (static_cast<int>(w.s.registry->state(b).block) == chestBlock) {
            chestBeside = true;
            break;
        }
        if (w.s.solidRender(b)) {
            if (solidSide >= 0) {
                solidSide = -1;
                break;
            }
            solidSide = d;
        }
    }
    if (!chestBeside) {
        int facing = kNorth;
        const auto solidAt = [&](int d) { return w.s.solidRender(w.get(x + kStep[d][0], y, z + kStep[d][2])); };
        if (solidSide >= 0) {
            facing = solidSide ^ 1;
        } else {
            if (solidAt(facing)) facing ^= 1;
            if (solidAt(facing)) facing = clockwise(facing);
            if (solidAt(facing)) facing ^= 1;
        }
        state = w.s.registry->with(state, "facing", dirName(facing));
    }
    w.set(x, y, z, state);
    w.lootSeed(x, y, z, table);
    return true;
}


}  // namespace sdetail

}  // namespace falcon
