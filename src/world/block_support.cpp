#include "falcon/assets/data_packs.hpp"
#include "falcon/world/block_support.hpp"

#include <array>
#include <cstdlib>
#include <cstring>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>

namespace falcon {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

std::string stripNamespace(std::string name) {
    if (name.rfind("minecraft:", 0) == 0) name.erase(0, 10);
    return name;
}

// The blocks of a block tag, following `#ns:other_tag` references.
void collectTag(const fs::path& tagDir, const BlockRegistry& registry, const std::string& tag, std::vector<std::uint8_t>& out, std::set<std::string>& seen) {
    if (!seen.insert(tag).second) return;
    std::istringstream in = datapacks::open(tagDir / (tag + ".json"));
    if (!in) return;
    json doc = json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (!doc.is_object() || !doc.contains("values") || !doc["values"].is_array()) return;
    for (const json& v : doc["values"]) {
        std::string id;
        if (v.is_string()) id = v.get<std::string>();
        else if (v.is_object() && v.contains("id") && v["id"].is_string()) id = v["id"].get<std::string>();
        if (id.empty()) continue;
        if (id[0] == '#') {
            collectTag(tagDir, registry, stripNamespace(id.substr(1)), out, seen);
        } else if (const auto block = registry.findBlock(id)) {
            out[static_cast<std::size_t>(*block)] = 1;
        }
    }
}

constexpr int kDx[6] = {1, -1, 0, 0, 0, 0}, kDy[6] = {0, 0, 1, -1, 0, 0}, kDz[6] = {0, 0, 0, 0, 1, -1};  // east, west, up, down, south, north
constexpr const char* kFaces[6] = {"east", "west", "up", "down", "south", "north"};
constexpr int kUp = 2, kDown = 3;
constexpr int kSideways[4] = {5, 0, 4, 1};  // north, east, south, west

int faceNamed(std::string_view v) {
    for (int f = 0; f < 6; ++f) {
        if (v == kFaces[f]) return f;
    }
    return -1;
}

int number(std::string_view v) {
    int n = 0;
    for (const char c : v) n = n * 10 + (c - '0');
    return n;
}

std::vector<std::uint8_t> tagBlocks(const fs::path& tagDir, const BlockRegistry& registry, const std::string& tag) {
    std::vector<std::uint8_t> out(registry.blocks().size(), 0);
    std::set<std::string> seen;
    collectTag(tagDir, registry, tag, out, seen);
    return out;
}

}  // namespace

std::shared_ptr<const BlockSupport> BlockSupport::loadFromGameData(const fs::path& dir, const BlockRegistry& registry, std::string& error) {
    // One for the registry while any is held: the session and each dimension's generation asked for their own (the Wii ran out of memory
    // reading the 2 MB file a third time, on the way through a portal). ponytail: one remembered, not one per folder; a mutex if threads load it.
    static std::weak_ptr<const BlockSupport> last;
    if (auto kept = last.lock(); kept && kept->registry_ == &registry) return kept;
    // Read up to one ']' after another (a state, or a block with its classes): the 2 MB in one piece found no room on the Wii once a world had been
    // played, and the next world did not open.
    std::ifstream in(dir / "block-behaviours.json", std::ios::binary);
    if (!in) {
        error = "block-behaviours.json is not in " + dir.string();
        return nullptr;
    }

    auto out = std::shared_ptr<BlockSupport>(new BlockSupport());
    out->registry_ = &registry;
    const std::size_t n = registry.blocks().size();
    out->soil_.assign(n, Soil::None);
    out->halfProperty_.assign(n, 0);
    out->torchKind_.assign(n, 0);
    out->join_.assign(n, 0);
    out->rule_.assign(n, Rule::None);

    // What holds each class up (its canSurvive); the first of a block's classes that is here says it, so a class comes before the one it extends.
    static constexpr struct {
        const char* cls;
        Rule rule;
    } kRules[] = {
        {"AbstractCrystalClusterBlock", Rule::BehindFull}, {"AmethystClusterBlock", Rule::BehindFull}, {"ShelfMushroomBlock", Rule::BehindFull}, {"BaseCoralWallFanBlock", Rule::BehindFull}, {"LadderBlock", Rule::BehindFull},
        {"RedstoneWallTorchBlock", Rule::BehindFull}, {"WallTorchBlock", Rule::BehindFull}, {"TripWireHookBlock", Rule::BehindFull},
        {"WallSignBlock", Rule::BehindSolid}, {"WallBannerBlock", Rule::BehindSolid},
        {"StandingSignBlock", Rule::BelowSolid}, {"BannerBlock", Rule::BelowSolid}, {"CakeBlock", Rule::BelowSolid}, {"CandleCakeBlock", Rule::BelowSolid},
        {"BaseCoralPlantTypeBlock", Rule::BelowFull}, {"LeafLitterBlock", Rule::BelowFull},
        {"BasePressurePlateBlock", Rule::BelowPlate}, {"BaseRailBlock", Rule::Rail}, {"DiodeBlock", Rule::BelowRigid},
        {"BaseTorchBlock", Rule::BelowCenter}, {"CandleBlock", Rule::BelowCenter}, {"LanternBlock", Rule::Lantern}, {"WeatheringLanternBlock", Rule::Lantern},
        {"CeilingHangingSignBlock", Rule::AboveCenter}, {"SporeBlossomBlock", Rule::AboveCenter}, {"HangingRootsBlock", Rule::AboveFull},
        {"MossyCarpetBlock", Rule::MossyCarpet}, {"CarpetBlock", Rule::BelowAny}, {"GrindstoneBlock", Rule::None}, {"FaceAttachedHorizontalDirectionalBlock", Rule::Attached},
        {"BellBlock", Rule::Bell}, {"RedstoneWireBlock", Rule::Wire}, {"DoorBlock", Rule::Door}, {"CocoaBlock", Rule::Cocoa}, {"TripWireBlock", Rule::Tripwire},
        {"CactusFlowerBlock", Rule::CactusFlower}, {"MushroomBlock", Rule::Mushroom}, {"LilyPadBlock", Rule::Water}, {"FrogspawnBlock", Rule::Water}, {"SeaPickleBlock", Rule::SeaPickle},
        {"SeagrassBlock", Rule::Seagrass}, {"TallSeagrassBlock", Rule::Seagrass}, {"SmallDripleafBlock", Rule::SmallDripleaf}, {"AzaleaBlock", Rule::Tagged}, {"StemBlock", Rule::Tagged},
        {"AttachedStemBlock", Rule::Tagged}, {"WitherRoseBlock", Rule::Tagged}, {"MangrovePropaguleBlock", Rule::Tagged}, {"PitcherCropBlock", Rule::Tagged},
        {"BambooSaplingBlock", Rule::Bamboo}, {"BambooStalkBlock", Rule::Bamboo}, {"BigDripleafBlock", Rule::BigDripleaf}, {"BigDripleafStemBlock", Rule::BigDripleafStem},
        {"SugarCaneBlock", Rule::SugarCane}, {"CactusBlock", Rule::Cactus}, {"ChorusPlantBlock", Rule::ChorusPlant}, {"ChorusFlowerBlock", Rule::ChorusFlower},
        {"WeepingVinesBlock", Rule::GrowDown}, {"WeepingVinesPlantBlock", Rule::GrowDown}, {"CaveVinesBlock", Rule::GrowDown}, {"CaveVinesPlantBlock", Rule::GrowDown},
        {"GrowingPlantBlock", Rule::GrowUp}, {"VineBlock", Rule::Vine}, {"MultifaceBlock", Rule::Multiface}, {"HangingMossBlock", Rule::HangingMoss}, {"SnowLayerBlock", Rule::Snow},
        {"ScaffoldingBlock", Rule::Scaffolding}, {"SpeleothemBlock", Rule::Spike}, {"FarmlandBlock", Rule::Farmland}, {"PathBlock", Rule::Path}, {"VegetationBlock", Rule::Plant},
    };
    static const std::string kName = "{\"name\":\"minecraft:", kStates = "\"states\":[[";
    std::map<std::uint32_t, std::uint16_t> kinds;
    bool inStates = false;
    std::string text;
    while (std::getline(in, text, ']')) {
        std::size_t p = 0;
        if (const std::size_t at = inStates ? std::string::npos : text.find(kStates); at != std::string::npos) {
            inStates = true, p = at + kStates.size() - 1;
            out->traitOf_.reserve(registry.stateCount());
        } else if (inStates) {
            inStates = text.starts_with(",[");
            p = 1;
        }
        // "states":[[262143,5,...],...]: each state's sturdy faces, then its flags (1 solid, 4 a redstone conductor, 8 a signal source, 16 read by comparators).
        if (inStates) {
            char* end = nullptr;
            const std::uint32_t faces = static_cast<std::uint32_t>(std::strtoul(text.c_str() + p + 1, &end, 10));
            const std::uint32_t flags = static_cast<std::uint32_t>(std::strtoul(end + 1, nullptr, 10));
            std::uint32_t tune = 0;
            if (const std::size_t quote = text.find('"', p); quote != std::string::npos) {
                std::string name = text.substr(quote + 1, text.find('"', quote + 1) - quote - 1);
                for (char& c : name) c = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
                tune = static_cast<std::uint32_t>(std::find(out->instruments_.begin(), out->instruments_.end(), name) - out->instruments_.begin());
                if (tune == out->instruments_.size()) out->instruments_.push_back(name);
            }
            const std::uint32_t t = (tune << 22) | (faces & 0x3FFFFu) | (flags & 1 ? kSolid : 0u) | (flags & 4 ? kConductor : 0u) | (flags & 8 ? kSignalSource : 0u) | (flags & 16 ? kAnalog : 0u);
            const auto [it, added] = kinds.emplace(t, static_cast<std::uint16_t>(out->traitKinds_.size()));
            if (added) out->traitKinds_.push_back(t);
            out->traitOf_.push_back(it->second);
            continue;
        }
        // The class chain of each block: {"name":"ns:tall_grass","class":["DoublePlantBlock","VegetationBlock","Block"], ...
        std::size_t at = text.find(kName);
        const std::size_t classAt = text.find("\"class\":[", at == std::string::npos ? 0 : at);
        if (at == std::string::npos || classAt == std::string::npos) continue;
        at += kName.size();
        const std::string name = text.substr(at, text.find('"', at) - at), chain = text.substr(classAt + 9);
        const auto block = registry.findBlock(name);
        if (!block) continue;
        const auto has = [&](const char* cls) { return chain.find(std::string("\"") + cls + "\"") != std::string::npos; };
        for (const auto& r : kRules) {
            if (!has(r.cls)) continue;
            out->rule_[static_cast<std::size_t>(*block)] = r.rule;
            break;
        }
        std::uint8_t& join = out->join_[static_cast<std::size_t>(*block)];
        join = (has("IronBarsBlock") ? kBars : 0) | (has("FenceBlock") ? kFence : 0) | (has("FenceGateBlock") ? kGate : 0) | (has("WallBlock") ? kWall : 0) | (has("StairBlock") ? kStairs : 0) |
               (has("LeavesBlock") || has("ShulkerBoxBlock") || name == "barrier" || name == "carved_pumpkin" || name == "jack_o_lantern" || name == "melon" ||
                        name == "pumpkin"
                    ? kNoJoin
                    : 0);
        // VegetationBlock's canSurvive is "a block of the tag below", and every plant inherits it (bushes, firefly bushes, flower beds,
        // grass, flowers, saplings, ...) except the classes that have rules of their own, which are left alone: mushrooms, seagrass, lily
        // pads, sea pickles, the nether plants, stems, dripleaf, azaleas, the cactus flower, leaf litter, mangrove propagules (below), the wither rose.
        static const char* const kOwnRules[] = {"MushroomBlock",   "SeagrassBlock",     "TallSeagrassBlock",  "LilyPadBlock",       "SeaPickleBlock",
                                                "NetherFungusBlock", "NetherRootsBlock", "NetherSproutsBlock", "NetherWartBlock",    "StemBlock",
                                                "AttachedStemBlock", "SmallDripleafBlock", "AzaleaBlock",      "CactusFlowerBlock",  "LeafLitterBlock",
                                                "MangrovePropaguleBlock", "WitherRoseBlock"};
        bool ownRules = false;
        for (const char* cls : kOwnRules) ownRules = ownRules || has(cls);
        Soil soil = Soil::None;
        // The nether plants stand on their own supports_<name> tag (nylium, soul soil, soul sand ...).
        const bool netherPlant = has("NetherFungusBlock") || has("NetherRootsBlock") || has("NetherSproutsBlock") || has("NetherWartBlock");
        if (netherPlant && datapacks::exists(dir / "data" / "minecraft" / "tags" / "block" / ("supports_" + name + ".json"))) {
            soil = Soil::Own;
            out->ownTags_[static_cast<std::size_t>(*block)] = tagBlocks(dir / "data" / "minecraft" / "tags" / "block", registry, "supports_" + name);
        } else if (has("MangrovePropaguleBlock") && datapacks::exists(dir / "data" / "minecraft" / "tags" / "block" / "supports_mangrove_propagule.json")) {
            soil = Soil::Own;  // (planted; a hanging one is under its leaves instead, see canSurvive)
            out->ownTags_[static_cast<std::size_t>(*block)] = tagBlocks(dir / "data" / "minecraft" / "tags" / "block", registry, "supports_mangrove_propagule");
        } else if (has("CropBlock")) soil = Soil::Crops;
        else if (has("DryVegetationBlock")) soil = Soil::Dry;
        else if (!ownRules && has("VegetationBlock")) soil = Soil::Vegetation;
        out->soil_[static_cast<std::size_t>(*block)] = soil;
    }
    out->traitKinds_.shrink_to_fit();
    for (std::size_t i = 0; i < n; ++i) {
        const std::string& blockName = registry.blocks()[i].name;
        if (blockName.size() >= 5 && blockName.compare(blockName.size() - 5, 5, "torch") == 0) out->torchKind_[i] = blockName.find("wall_torch") != std::string::npos ? 2 : 1;
        // SignBlock / BannerBlock: a standing one needs a solid block below, a wall one the block behind; a ceiling hanging sign the block above.
        // ponytail: "solid" is a full collision box (the game asks BlockState.isSolid); a wall hanging sign is never knocked off.
        const auto ends = [&](const char* t) { const std::size_t n = std::strlen(t); return blockName.size() >= n && blockName.compare(blockName.size() - n, n, t) == 0; };
        if (ends("_wall_hanging_sign")) {
        } else if (ends("_hanging_sign")) out->torchKind_[i] = 3;
        else if (ends("_wall_sign") || ends("_wall_banner")) out->torchKind_[i] = 2;
        else if (ends("_sign") || ends("_banner")) out->torchKind_[i] = 1;
        for (const BlockProperty& p : registry.blocks()[i].properties) {
            if (p.name == "half" && std::find(p.values.begin(), p.values.end(), "lower") != p.values.end()) out->halfProperty_[i] = 1;
        }
    }
    const fs::path tagDir = dir / "data" / "minecraft" / "tags" / "block";
    out->vegetationTag_ = tagBlocks(tagDir, registry, "supports_vegetation");
    out->cropsTag_ = tagBlocks(tagDir, registry, "supports_crops");
    out->dryTag_ = tagBlocks(tagDir, registry, "supports_dry_vegetation");
    const std::vector<std::uint8_t> wooden = tagBlocks(tagDir, registry, "wooden_fences");
    for (std::size_t i = 0; i < n; ++i) out->join_[i] |= wooden[i] != 0 ? kWoodenFence : 0;
    out->atEdge_.assign(n, 0);
    static const std::set<std::string, std::less<>> kWaits = {"sugar_cane", "cactus", "bamboo", "kelp", "kelp_plant", "cave_vines", "cave_vines_plant", "twisting_vines",
        "twisting_vines_plant", "weeping_vines", "weeping_vines_plant", "pointed_dripstone", "sulfur_spike", "icicle", "farmland", "dirt_path", "chorus_plant",
        "chorus_flower", "scaffolding", "hanging_moss", "pale_hanging_moss"};
    for (std::size_t i = 0; i < n; ++i) {
        const Block b = registry.defaultState(static_cast<int>(i));
        const StateInfo& state = registry.state(b);
        const std::string& name = registry.blocks()[i].name;
        const bool plain = state.has(kStateAir) || state.has(kStateOpaqueCube) || state.has(kStateLiquid) || name.ends_with("leaves");
        out->atEdge_[i] = (plain && registry.get(b, "snowy").empty()) || kWaits.count(name) != 0 ? 0 : 1;  // (snowy: podzol a tree puts under snow)
    }
    out->wallPostOverride_ = tagBlocks(tagDir, registry, "wall_post_override");
    for (const char* tag : {"supports_bamboo", "supports_big_dripleaf", "supports_cactus", "supports_chorus_flower", "supports_chorus_plant", "supports_cocoa", "support_override_cactus_flower",
                            "overrides_mushroom_light_requirement", "supports_lily_pad", "cannot_support_seagrass", "cannot_support_kelp", "supports_small_dripleaf", "supports_azalea",
                            "supports_wither_rose", "supports_mangrove_propagule", "supports_hanging_mangrove_propagule", "supports_melon_stem", "supports_pumpkin_stem", "supports_sugar_cane",
                            "supports_sugar_cane_adjacently", "cannot_support_snow_layer", "support_override_snow_layer", "maintains_farmland"}) {
        out->tags_[tag] = tagBlocks(tagDir, registry, tag);
    }
    last = out;
    return out;
}

bool BlockSupport::isDoubleHalf(Block block) const {
    const int b = registry_->state(block).block;
    if (halfProperty_[static_cast<std::size_t>(b)] == 0) return false;
    if (registry_->type(b).name != "pitcher_crop" || registry_->get(block, "half") == "upper") return true;
    const std::string_view age = registry_->get(block, "age");
    return age == "3" || age == "4";  // (PitcherCropBlock.isDouble: one block until then)
}

bool BlockSupport::isLowerHalf(Block block) const { return isDoubleHalf(block) && registry_->get(block, "half") == "lower"; }

bool upperHalfFits(const BlockRegistry& registry, Block lower, Block above) {
    return registry.isAir(above) || (registry.type(lower).name == "tall_seagrass" && registry.state(above).has(kStateWater));
}

Block BlockSupport::upperHalf(Block lower) const { return registry_->with(lower, "half", "upper"); }

bool BlockSupport::needsSoil(Block block) const {
    return soil_[static_cast<std::size_t>(registry_->state(block).block)] != Soil::None;
}

bool BlockSupport::canSurvive(Block block, int x, int y, int z, const Reader& at) const {
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    const Soil soil = soil_[index];
    // The upper half of a double block stands on its lower half; everything else on its soil.
    if (halfProperty_[index] != 0 && registry_->get(block, "half") == "upper") {
        const Block below = at(x, y - 1, z);
        return registry_->state(below).block == registry_->state(block).block && registry_->get(below, "half") == "lower";
    }
    if (soil == Soil::Own && registry_->get(block, "hanging") == "true") {  // MangrovePropaguleBlock.canSurvive
        return registry_->type(at(x, y + 1, z)).name == "mangrove_leaves";
    }
    if (torchKind_[index] != 0) {  // TorchBlock.canSurvive: a sturdy block below; WallTorchBlock: one behind (opposite to where it faces)
        int dx = 0, dy = 0, dz = 0;
        if (torchKind_[index] == 1) {
            dy = -1;
        } else if (torchKind_[index] == 3) {
            dy = 1;
        } else {
            const std::string_view facing = registry_->get(block, "facing");
            dx = facing == "east" ? -1 : facing == "west" ? 1 : 0;
            dz = facing == "south" ? -1 : facing == "north" ? 1 : 0;
        }
        return registry_->state(at(x + dx, y + dy, z + dz)).has(kStateFullCollision);
    }
    if (soil == Soil::None) return true;
    const std::size_t under = static_cast<std::size_t>(registry_->state(at(x, y - 1, z)).block);
    switch (soil) {
        case Soil::Vegetation: return vegetationTag_[under] != 0;
        case Soil::Crops: return cropsTag_[under] != 0;
        case Soil::Dry: return dryTag_[under] != 0;
        case Soil::Own: {
            const auto it = ownTags_.find(index);
            return it != ownTags_.end() && it->second[under] != 0;
        }
        case Soil::None: break;
    }
    return true;
}

bool BlockSupport::sturdy(Block b, int face, Hold hold) const {
    static constexpr int kBit[6] = {5, 4, 1, 0, 3, 2};  // (Direction's order: down, up, north, south, west, east)
    return (traits(b) >> (kBit[face] + 6 * static_cast<int>(hold)) & 1u) != 0;
}

const std::string& BlockSupport::instrument(Block b) const {
    static const std::string kHarp = "harp";
    const std::uint32_t i = traits(b) >> 22;
    return i < instruments_.size() ? instruments_[i] : kHarp;
}

bool BlockSupport::attaches(Block b, int face) const { return sturdy(b, face) || registry_->state(b).has(kStateFullCollision); }

int BlockSupport::scaffoldDistance(int x, int y, int z, const Reader& at) const {  // ScaffoldingBlock.getDistance
    const Block below = at(x, y - 1, z);
    const auto scaffold = [&](Block b) { return rule_[static_cast<std::size_t>(registry_->state(b).block)] == Rule::Scaffolding; };
    int best = 7;
    if (scaffold(below)) best = number(registry_->get(below, "distance"));
    else if (sturdy(below, kUp)) return 0;
    for (const int d : kSideways) {
        if (const Block side = at(x + kDx[d], y, z + kDz[d]); scaffold(side)) best = std::min(best, number(registry_->get(side, "distance")) + 1);
        if (best == 1) break;
    }
    return best;
}

bool BlockSupport::stands(Block block, int x, int y, int z, const Reader& at) const {
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    const Rule rule = rule_[index];
    if (rule == Rule::None || traitOf_.empty()) return rule == Rule::None || canSurvive(block, x, y, z, at);
    const auto named = [&](Block b) -> const std::string& { return registry_->type(b).name; };
    const auto same = [&](Block b) { return static_cast<std::size_t>(registry_->state(b).block) == index; };
    const auto beside = [&](int d) { return at(x + kDx[d], y + kDy[d], z + kDz[d]); };
    if (halfProperty_[index] != 0 && registry_->get(block, "half") == "upper") return canSurvive(block, x, y, z, at);  // (it stands on its lower half)
    const Block below = at(x, y - 1, z);
    switch (rule) {
        case Rule::BelowFull:
        case Rule::Door: return sturdy(below, kUp);
        case Rule::BelowRigid: return sturdy(below, kUp, kRigid);
        case Rule::Rail: {  // BaseRailBlock.shouldBeRemoved: a slope needs the block it climbs to as well
            const std::string_view shape = registry_->get(block, "shape");
            const int up = shape.starts_with("ascending_") ? faceNamed(shape.substr(10)) : -1;
            return sturdy(below, kUp, kRigid) && (up < 0 || sturdy(beside(up), kUp, kRigid));
        }
        case Rule::BelowCenter: return sturdy(below, kUp, kCenter);
        case Rule::BelowPlate: return sturdy(below, kUp, kRigid) || sturdy(below, kUp, kCenter);
        case Rule::BelowSolid: return solid(below);
        case Rule::BelowAny: return !registry_->isAir(below);
        case Rule::MossyCarpet: return registry_->get(block, "bottom") == "true" ? !registry_->isAir(below) : same(below) && registry_->get(below, "bottom") == "true";
        case Rule::Wire: return sturdy(below, kUp) || named(below) == "hopper";
        case Rule::BehindFull:
        case Rule::BehindSolid: {
            const int f = faceNamed(registry_->get(block, "facing"));
            if (f < 0) return true;
            return rule == Rule::BehindSolid ? solid(beside(f ^ 1)) : sturdy(beside(f ^ 1), f);
        }
        case Rule::AboveCenter: return sturdy(beside(kUp), kDown, kCenter);
        case Rule::AboveFull: return sturdy(beside(kUp), kDown);
        case Rule::Lantern: return registry_->get(block, "hanging") == "true" ? sturdy(beside(kUp), kDown, kCenter) : sturdy(below, kUp, kCenter);
        case Rule::Attached: {  // FaceAttachedHorizontalDirectionalBlock: a lever or a button on a floor, a ceiling or a wall
            const std::string_view face = registry_->get(block, "face");
            const int out = face == "floor" ? kUp : face == "ceiling" ? kDown : faceNamed(registry_->get(block, "facing"));
            return out < 0 || sturdy(beside(out ^ 1), out);
        }
        case Rule::Bell: {
            const std::string_view how = registry_->get(block, "attachment");
            if (how == "ceiling") return sturdy(beside(kUp), kDown, kCenter);
            const int f = how == "floor" ? kDown : faceNamed(registry_->get(block, "facing"));
            return f < 0 || sturdy(beside(f), f ^ 1);
        }
        case Rule::Cocoa: {
            const int f = faceNamed(registry_->get(block, "facing"));
            return f < 0 || in("supports_cocoa", beside(f));
        }
        case Rule::CactusFlower: return in("support_override_cactus_flower", below) || sturdy(below, kUp, kCenter);
        case Rule::Mushroom: return in("overrides_mushroom_light_requirement", below) || registry_->state(below).has(kStateOpaqueCube);
        case Rule::Water:  // LilyPadBlock, FrogspawnBlock: on water (or, a lily pad, ice)
            return (registry_->state(below).has(kStateWater) && registry_->state(below).fluidLevel == 0) || (named(block) == "lily_pad" && in("supports_lily_pad", below));
        case Rule::SeaPickle: return sturdy(below, kUp) || sturdy(below, kUp, kCenter);
        case Rule::Seagrass: return sturdy(below, kUp) && !in("cannot_support_seagrass", below);
        case Rule::SmallDripleaf:
            return in("supports_small_dripleaf", below) ||
                   ((registry_->get(block, "waterlogged") == "true" || registry_->state(at(x, y, z)).has(kStateWater)) && vegetationTag_[static_cast<std::size_t>(registry_->state(below).block)] != 0);
        case Rule::Tagged: {
            const std::string& n = named(block);
            if (n == "mangrove_propagule" && registry_->get(block, "hanging") == "true") return in("supports_hanging_mangrove_propagule", beside(kUp));
            if (n == "pitcher_crop") return cropsTag_[static_cast<std::size_t>(registry_->state(below).block)] != 0;
            return in(n.ends_with("azalea") ? "supports_azalea" : n.ends_with("melon_stem") ? "supports_melon_stem" : n.ends_with("pumpkin_stem") ? "supports_pumpkin_stem"
                      : n == "wither_rose"  ? "supports_wither_rose"
                                            : "supports_mangrove_propagule",
                      below);
        }
        case Rule::Bamboo: return in("supports_bamboo", below);
        case Rule::BigDripleaf: return same(below) || named(below) == "big_dripleaf_stem" || in("supports_big_dripleaf", below);
        case Rule::BigDripleafStem: {
            const Block above = beside(kUp);
            return (same(below) || in("supports_big_dripleaf", below)) && (same(above) || named(above) == "big_dripleaf");
        }
        case Rule::SugarCane: {
            if (same(below)) return true;
            if (!in("supports_sugar_cane", below)) return false;
            for (const int d : kSideways) {
                const Block b = at(x + kDx[d], y - 1, z + kDz[d]);
                if (registry_->state(b).has(kStateWater) || in("supports_sugar_cane_adjacently", b)) return true;
            }
            return false;
        }
        case Rule::Cactus: {
            for (const int d : kSideways) {
                if (const Block b = beside(d); solid(b) || registry_->state(b).has(kStateLava)) return false;
            }
            return (same(below) || in("supports_cactus", below)) && !registry_->state(beside(kUp)).has(kStateLiquid);
        }
        case Rule::ChorusFlower: {
            if (named(below) == "chorus_plant" || in("supports_chorus_flower", below)) return true;
            if (!registry_->isAir(below)) return false;
            int stems = 0;
            for (const int d : kSideways) {
                const Block b = beside(d);
                if (named(b) == "chorus_plant") ++stems;
                else if (!registry_->isAir(b)) return false;
            }
            return stems == 1;
        }
        case Rule::ChorusPlant: {
            const bool boxed = !registry_->isAir(beside(kUp)) && !registry_->isAir(below);
            for (const int d : kSideways) {
                if (!same(beside(d))) continue;
                if (boxed) return false;
                const Block under = at(x + kDx[d], y - 1, z + kDz[d]);
                if (same(under) || in("supports_chorus_plant", under)) return true;
            }
            return same(below) || in("supports_chorus_plant", below);
        }
        case Rule::GrowDown:
        case Rule::GrowUp: {  // GrowingPlantBlock: from the block it grows out of, or more of itself (the head `kelp`, the body `kelp_plant`)
            const int grows = rule == Rule::GrowUp ? kUp : kDown;
            const Block from = beside(grows ^ 1);
            const std::string &mine = named(block), &theirs = named(from);
            const std::string head = mine.ends_with("_plant") ? mine.substr(0, mine.size() - 6) : mine;
            if (head == "kelp" && in("cannot_support_kelp", from)) return false;
            return theirs == head || (theirs.starts_with(head) && theirs.size() == head.size() + 6 && theirs.ends_with("_plant")) || sturdy(from, grows);
        }
        case Rule::HangingMoss: return same(beside(kUp)) || attaches(beside(kUp), kDown);
        case Rule::Vine:
        case Rule::Multiface: {
            const Block now = afterNeighborChange(block, x, y, z, at);
            return !registry_->isAir(now);
        }
        case Rule::Snow:
            if (in("cannot_support_snow_layer", below)) return false;
            return in("support_override_snow_layer", below) || attaches(below, kUp) || (same(below) && registry_->get(below, "layers") == "8");
        case Rule::Scaffolding: return scaffoldDistance(x, y, z, at) < 7;
        case Rule::Spike: {  // SpeleothemBlock: a stalactite hangs from what is above, a stalagmite stands on what is below, or from more of itself
            const int tip = registry_->get(block, "vertical_direction") == "down" ? kDown : kUp;
            const Block root = beside(tip ^ 1);
            return sturdy(root, tip) || (same(root) && registry_->get(root, "vertical_direction") == registry_->get(block, "vertical_direction"));
        }
        case Rule::Farmland: return !solid(beside(kUp)) || in("maintains_farmland", beside(kUp));
        case Rule::Path: return !solid(beside(kUp)) || (join_[static_cast<std::size_t>(registry_->state(beside(kUp)).block)] & kGate) != 0;
        case Rule::Tripwire: return true;
        case Rule::None:
        case Rule::Plant: break;
    }
    return canSurvive(block, x, y, z, at);
}

Block BlockSupport::afterNeighborChange(Block block, int x, int y, int z, const Reader& at) const {
    if (registry_->isAir(block)) return block;
    const std::size_t index = static_cast<std::size_t>(registry_->state(block).block);
    if (isDoubleHalf(block)) {
        // DoublePlantBlock.updateShape / DoorBlock.updateShape: each half needs the other one, of the same block.
        const bool lower = registry_->get(block, "half") == "lower";
        const Block other = at(x, y + (lower ? 1 : -1), z);
        if (registry_->state(other).block != registry_->state(block).block || registry_->get(other, "half") == registry_->get(block, "half")) {
            return commonBlocks().air;
        }
        if (lower && !stands(block, x, y, z, at)) return commonBlocks().air;  // the soil under the lower half
        return block;
    }
    if (const std::string_view part = registry_->get(block, "part"); part == "foot" || part == "head") {
        // BedBlock.updateShape: each half needs the other, of the same bed, a step along its facing (the head) or back (the foot)
        const std::string_view f = registry_->get(block, "facing");
        const int s = part == "foot" ? 1 : -1;
        const Block other = at(x + s * (f == "east" ? 1 : f == "west" ? -1 : 0), y, z + s * (f == "south" ? 1 : f == "north" ? -1 : 0));
        if (registry_->state(other).block != registry_->state(block).block || registry_->get(other, "part") == part) return commonBlocks().air;
        return block;
    }
    const auto beside = [&](int d) { return at(x + kDx[d], y + kDy[d], z + kDz[d]); };
    const auto same = [&](Block b) { return static_cast<std::size_t>(registry_->state(b).block) == index; };
    switch (rule_[index]) {
        case Rule::Vine: {  // VineBlock.getUpdatedState: each side needs a full face, or the vine above to have that side; the top a full face
            const Block above = beside(kUp);
            bool any = false;
            Block out = block;
            for (const int d : {5, 0, 4, 1, kUp}) {
                if (registry_->get(block, kFaces[d]) != "true") continue;
                const bool held = attaches(beside(d), d ^ 1) || (d != kUp && same(above) && registry_->get(above, kFaces[d]) == "true");
                if (held) any = true;
                else out = registry_->with(out, kFaces[d], "false");
            }
            return any ? out : commonBlocks().air;
        }
        case Rule::Multiface: {  // MultifaceBlock.updateShape (glow lichen, sculk veins, resin): a side lets go with what it was on
            bool any = false;
            Block out = block;
            for (int d = 0; d < 6; ++d) {
                if (registry_->get(block, kFaces[d]) != "true") continue;
                if (attaches(beside(d), d ^ 1)) any = true;
                else out = registry_->with(out, kFaces[d], "false");
            }
            return any ? out : commonBlocks().air;
        }
        case Rule::Bell: {  // BellBlock.updateShape: a bell between two walls hangs on the one that is left, and one on a wall takes a second
            const std::string_view how = registry_->get(block, "attachment");
            if (how != "single_wall" && how != "double_wall") break;
            const int f = faceNamed(registry_->get(block, "facing"));
            if (f < 0) break;
            const bool on = attaches(beside(f), f ^ 1), across = attaches(beside(f ^ 1), f);
            if (!on && !(across && how == "double_wall")) return commonBlocks().air;
            const Block out = registry_->with(block, "attachment", on && across ? "double_wall" : "single_wall");
            return on ? out : registry_->with(out, "facing", kFaces[f ^ 1]);
        }
        case Rule::Farmland:
        case Rule::Path:  // (turned back to dirt under a solid block)
            return stands(block, x, y, z, at) ? block : registry_->find("dirt").value_or(block);
        default: break;
    }
    if (!stands(block, x, y, z, at)) {
        if (rule_[index] == Rule::Spike && registry_->get(block, "vertical_direction") == "down") return block;  // (it falls instead: BlockPhysics::tryFall)
        return commonBlocks().air;
    }
    switch (rule_[index]) {
        case Rule::GrowDown:
        case Rule::GrowUp: {  // GrowingPlantHeadBlock / GrowingPlantBodyBlock.updateShape: the last piece is the head, the others the body
            const std::string& name = registry_->type(block).name;
            const bool body = name.ends_with("_plant");
            const std::string head = body ? name.substr(0, name.size() - 6) : name;
            const std::string& next = registry_->type(beside(rule_[index] == Rule::GrowUp ? kUp : kDown)).name;
            const bool more = next == head || next == head + "_plant";
            if (more == body) return block;
            const auto other = registry_->find(more ? head + "_plant" : head);
            return other ? registry_->with(*other, "berries", registry_->get(block, "berries")) : block;
        }
        case Rule::Tripwire:
        case Rule::ChorusPlant:
        case Rule::Scaffolding: return withConnections(block, x, y, z, at);
        case Rule::MossyCarpet: {  // (the upper piece goes with its last arm)
            const Block now = mossyCarpetArms(block, x, y, z, at, false);
            if (registry_->get(now, "bottom") == "true") return now;
            for (const int d : kSideways) {
                if (registry_->get(now, kFaces[d]) != "none") return now;
            }
            return commonBlocks().air;
        }
        case Rule::Spike: {  // SpeleothemBlock.calculateSpeleothemThickness
            const std::string_view dir = registry_->get(block, "vertical_direction");
            const int tip = dir == "down" ? kDown : kUp;
            const Block ahead = beside(tip), root = beside(tip ^ 1);
            const char* thick = "tip";
            if (same(ahead) && registry_->get(ahead, "vertical_direction") != dir) {
                if (registry_->get(block, "thickness") == "tip_merge") thick = "tip_merge";
            } else if (same(ahead)) {
                const std::string_view t = registry_->get(ahead, "thickness");
                thick = t == "tip" || t == "tip_merge" ? "frustum" : same(root) && registry_->get(root, "vertical_direction") == dir ? "middle" : "base";
            }
            return registry_->with(block, "thickness", thick);
        }
        default: break;
    }
    if ((join_[index] & (kBars | kFence | kGate | kStairs | kWall)) != 0) return withConnections(block, x, y, z, at);
    // SnowyDirtBlock.updateShape: grass, podzol and mycelium are snowy while snow (#snow: a layer, a block, powder snow) is on top.
    if (const std::string_view snowy = registry_->get(block, "snowy"); !snowy.empty()) {
        const std::string& above = registry_->type(at(x, y + 1, z)).name;
        const bool now = above == "snow" || above == "snow_block" || above == "powder_snow";
        if (now != (snowy == "true")) return registry_->with(block, "snowy", now ? "true" : "false");
    }
    return block;
}

void BlockSupport::updateShapeAtEdge(const std::vector<std::array<int, 3>>& placed, const Reader& at, const std::function<void(int x, int y, int z, Block)>& set) const {
    if (placed.empty()) return;
    std::array<int, 3> least = placed[0], most = placed[0];
    for (const auto& p : placed) {
        for (std::size_t a = 0; a < 3; ++a) least[a] = std::min(least[a], p[a]), most[a] = std::max(most[a], p[a]);
    }
    const std::array<int, 3> size{most[0] - least[0] + 1, most[1] - least[1] + 1, most[2] - least[2] + 1};
    const auto cell = [&](const std::array<int, 3>& p) { return static_cast<std::size_t>((p[0] * size[1] + p[1]) * size[2] + p[2]); };
    std::vector<bool> full(static_cast<std::size_t>(size[0]) * static_cast<std::size_t>(size[1]) * static_cast<std::size_t>(size[2]), false);
    for (const auto& p : placed) full[cell({p[0] - least[0], p[1] - least[1], p[2] - least[2]})] = true;
    const auto look = [&](int x, int y, int z, int from) {  // (`from`: the way to the neighbour)
        const Block b = at(x, y, z);
        const std::size_t block = static_cast<std::size_t>(registry_->state(b).block);
        if (atEdge_[block] == 0 || (rule_[block] == Rule::Vine && from == kDown)) return;
        if (rule_[block] == Rule::Cocoa && registry_->get(b, "facing") != kFaces[from]) return;  // (a pod may hang on the dirt under the trunk)
        if (const Block now = afterNeighborChange(b, x, y, z, at); now != b) set(x, y, z, now);
    };
    const auto edge = [&](const std::array<int, 3>& p, int d) {
        const int x = p[0] + least[0], y = p[1] + least[1], z = p[2] + least[2];
        look(x, y, z, d);
        look(x + kDx[d], y + kDy[d], z + kDz[d], d ^ 1);
    };
    static constexpr struct {
        std::size_t outer, inner, along;
        int back;  // (the way back along it; the way on is back ^ 1)
    } kPasses[3] = {{0, 1, 2, 5}, {2, 0, 1, 3}, {1, 2, 0, 1}};
    for (const auto& pass : kPasses) {
        std::array<int, 3> p{};
        for (p[pass.outer] = 0; p[pass.outer] < size[pass.outer]; ++p[pass.outer]) {
            for (p[pass.inner] = 0; p[pass.inner] < size[pass.inner]; ++p[pass.inner]) {
                bool was = false;
                for (int n = 0; n <= size[pass.along]; ++n) {
                    p[pass.along] = n;
                    const bool is = n < size[pass.along] && full[cell(p)];
                    if (is && !was) edge(p, pass.back);
                    if (was && !is) {
                        --p[pass.along];
                        edge(p, pass.back ^ 1);
                    }
                    was = is;
                }
            }
        }
    }
}

Block BlockSupport::mossyCarpetArms(Block carpet, int x, int y, int z, const Reader& at, bool anew) const {
    const Block above = at(x, y + 1, z), below = at(x, y - 1, z);
    const auto isCarpet = [&](Block b) { return registry_->state(b).block == registry_->state(carpet).block; };
    const bool base = registry_->get(carpet, "bottom") == "true";
    for (const int d : kSideways) {
        std::string side = "none";
        if (attaches(at(x + kDx[d], y, z + kDz[d]), d ^ 1)) side = anew || base ? "low" : std::string(registry_->get(carpet, kFaces[d]));
        if (side == "low") {
            if (isCarpet(above) && registry_->get(above, kFaces[d]) != "none" && registry_->get(above, "bottom") != "true") side = "tall";
            if (!base && isCarpet(below) && registry_->get(below, kFaces[d]) == "none") side = "none";
        }
        carpet = registry_->with(carpet, kFaces[d], side);
    }
    return carpet;
}

Block BlockSupport::withConnections(Block block, int x, int y, int z, const Reader& at) const {
    const std::size_t self = static_cast<std::size_t>(registry_->state(block).block);
    const std::uint8_t mine = join_[self];
    const Rule rule = rule_[self];
    if (rule == Rule::Tripwire) {  // TripWireBlock.shouldConnectTo: more string, or a hook turned to it
        for (const int d : kSideways) {
            const Block other = at(x + kDx[d], y, z + kDz[d]);
            const bool joins = static_cast<std::size_t>(registry_->state(other).block) == self ||
                               (registry_->type(other).name == "tripwire_hook" && registry_->get(other, "facing") == kFaces[d ^ 1]);
            block = registry_->with(block, kFaces[d], joins ? "true" : "false");
        }
        return block;
    }
    if (rule == Rule::ChorusPlant) {
        for (int d = 0; d < 6; ++d) {
            const Block other = at(x + kDx[d], y + kDy[d], z + kDz[d]);
            const std::string& n = registry_->type(other).name;
            block = registry_->with(block, kFaces[d], n == "chorus_plant" || n == "chorus_flower" || (d == kDown && in("supports_chorus_plant", other)) ? "true" : "false");
        }
        return block;
    }
    if (rule == Rule::Scaffolding) {
        const int distance = scaffoldDistance(x, y, z, at);
        const bool bottom = distance > 0 && static_cast<std::size_t>(registry_->state(at(x, y - 1, z)).block) != self;
        return registry_->with(registry_->with(block, "distance", std::to_string(distance)), "bottom", bottom ? "true" : "false");
    }
    if ((mine & kStairs) != 0) {
        // StairBlock.getStairsShape: stairs of the same half turned a quarter from these make a corner: an outer one when they are behind (the
        // high side), an inner one in front, unless the block on that side carries this one straight on (canTakeShape).
        static constexpr std::string_view kTurn[4] = {"north", "east", "south", "west"};  // clockwise
        static constexpr int kDx[4] = {0, 1, 0, -1}, kDz[4] = {-1, 0, 1, 0};
        const std::string_view half = registry_->get(block, "half");
        const auto facingAt = [&](int d) {  // which way the stairs of this half on that side face; -1: none there
            const Block other = at(x + kDx[d], y, z + kDz[d]);
            if ((join_[static_cast<std::size_t>(registry_->state(other).block)] & kStairs) == 0 || registry_->get(other, "half") != half) return -1;
            return static_cast<int>(std::find(kTurn, kTurn + 4, registry_->get(other, "facing")) - kTurn);
        };
        const int facing = static_cast<int>(std::find(kTurn, kTurn + 4, registry_->get(block, "facing")) - kTurn);
        if (facing == 4) return block;
        const char* shape = "straight";
        const int behind = facingAt(facing), front = facingAt((facing + 2) & 3);
        if (behind >= 0 && ((behind ^ facing) & 1) != 0 && facingAt((behind + 2) & 3) != facing) shape = behind == ((facing + 3) & 3) ? "outer_left" : "outer_right";
        else if (front >= 0 && ((front ^ facing) & 1) != 0 && facingAt(front) != facing) shape = front == ((facing + 3) & 3) ? "inner_left" : "inner_right";
        return registry_->with(block, "shape", shape);
    }
    static constexpr struct {
        const char* name;
        int dx, dz;
    } kSides[4] = {{"north", 0, -1}, {"east", 1, 0}, {"south", 0, 1}, {"west", -1, 0}};
    const auto holds = [&](Block other, std::string_view side) {  // BlockState.isFaceSturdy: the face turned to this block
        return traitOf_.empty() ? registry_->state(other).has(kStateFullCollision) : sturdy(other, faceNamed(side) ^ 1);
    };
    if ((mine & kWall) != 0) {
        // WallBlock.getUpdatedState: a side joins a wall, bars or a pane, a full block that is not an exception, or a fence gate turned to it (connectsTo).
        // A joined side is tall where the block above covers it (isCovered), low otherwise. The post (shouldRaisePost) goes up under a wall with
        // its post up, at an end, a corner or a T; not where the walls run straight or cross, unless the block above is in #wall_post_override
        // or covers the post and the arms are low. ponytail: "covers" is a full collision box above, or a wall above with that arm.
        const Block above = at(x, y + 1, z);
        const std::size_t aboveIndex = static_cast<std::size_t>(registry_->state(above).block);
        const bool aboveFull = !registry_->isAir(above) && registry_->state(above).has(kStateFullCollision);
        const bool aboveWall = (join_[aboveIndex] & kWall) != 0;
        bool joined[4];
        for (int i = 0; i < 4; ++i) {
            const Block other = at(x + kSides[i].dx, y, z + kSides[i].dz);
            const std::size_t index = static_cast<std::size_t>(registry_->state(other).block);
            const std::uint8_t theirs = join_[index];
            const std::string_view facing = (theirs & kGate) != 0 ? registry_->get(other, "facing") : std::string_view();
            const bool gateSideOn = !facing.empty() && ((facing == "east" || facing == "west") == (kSides[i].dx == 0));
            const bool sturdy = (theirs & kNoJoin) == 0 && holds(other, kSides[i].name);
            // Walls do not join fences: Horizon's wall_connects_to (REFERENCE/horizon-main/crates/horizon-world/src/level/shapes.rs) has no fence case.
            joined[i] = (theirs & (kWall | kBars)) != 0 || sturdy || gateSideOn;
        }
        bool tall[4];
        for (int i = 0; i < 4; ++i) tall[i] = joined[i] && (aboveFull || (aboveWall && registry_->get(above, kSides[i].name) != "none"));
        const bool endOrCorner = (!joined[0] && !joined[1] && !joined[2] && !joined[3]) || joined[0] != joined[2] || joined[1] != joined[3];
        const bool tallStraight = (tall[0] && tall[2]) || (tall[1] && tall[3]);
        const bool up = (aboveWall && registry_->get(above, "up") == "true") || endOrCorner ||
                        (!tallStraight && (wallPostOverride_[aboveIndex] != 0 || aboveFull));
        Block out = registry_->with(block, "up", up ? "true" : "false");
        for (int i = 0; i < 4; ++i) out = registry_->with(out, kSides[i].name, !joined[i] ? "none" : tall[i] ? "tall" : "low");
        return out;
    }
    if ((mine & kGate) != 0) {  // FenceGateBlock: three pixels lower with a wall at either end
        const bool alongX = registry_->get(block, "facing") == "north" || registry_->get(block, "facing") == "south";
        const auto wall = [&](int d) { return (join_[static_cast<std::size_t>(registry_->state(at(x + (alongX ? d : 0), y, z + (alongX ? 0 : d))).block)] & kWall) != 0; };
        return registry_->with(block, "in_wall", wall(1) || wall(-1) ? "true" : "false");
    }
    if ((mine & (kBars | kFence)) == 0) return block;
    for (const auto& side : kSides) {
        const Block other = at(x + side.dx, y, z + side.dz);
        const std::size_t index = static_cast<std::size_t>(registry_->state(other).block);
        const std::uint8_t theirs = join_[index];
        const bool sturdy = (theirs & kNoJoin) == 0 && holds(other, side.name);
        bool joins = sturdy;
        if (mine & kBars) joins = joins || (theirs & (kBars | kWall)) != 0;
        if (mine & kFence) {
            // (FenceBlock.isSameFence: wooden fences join each other, any other fence only its own kind; a gate side on, FenceGateBlock.connectsToDirection)
            const bool sameFence = (theirs & kFence) != 0 && (index == self || ((theirs & mine & kWoodenFence) != 0));
            const std::string_view facing = (theirs & kGate) != 0 ? registry_->get(other, "facing") : std::string_view();
            const bool gateSideOn = !facing.empty() && ((facing == "east" || facing == "west") == (side.dx == 0));
            joins = joins || sameFence || gateSideOn;
        }
        block = registry_->with(block, side.name, joins ? "true" : "false");
    }
    return block;
}

bool BlockSupport::isTorch(Block block) const { return torchKind_[static_cast<std::size_t>(registry_->state(block).block)] != 0; }

}  // namespace falcon
