// Jigsaw structures (JigsawStructure, JigsawPlacement, the pool elements): villages, outposts, camps, trail ruins, ancient cities,
// trial chambers (docs/horizon-parity-gaps.md §1.5). Horizon is a behaviour reference only (LGPL).

#include "falcon/assets/data_packs.hpp"
#include "structure_jigsaw.hpp"

#include <cstdio>
#include <cstdlib>
#include <deque>
#include <limits>
#include <mutex>
#include <set>

namespace falcon {

using worldgen::JsonValue;

namespace sdetail {

const std::string* JigsawName::kept(const std::string& text) {
    static std::mutex mutex;
    static std::set<std::string> all;
    const std::lock_guard<std::mutex> lock(mutex);
    return &*all.insert(text).first;
}

namespace {

// The jigsaw blocks of one palette of a template turned by `rotation`, placed at 0, 0, 0, in the template's order (what shuffledJigsaws starts from).
std::vector<JigsawBlock> jigsawsOf(const StructureSystem::Impl& s, const StructureTemplate& tmpl, std::size_t palette, int rotation) {
    std::vector<JigsawBlock> out;
    static const char* const kNames[6] = {"down", "up", "north", "south", "west", "east"};
    const auto dirOf = [](std::string_view n) -> int {
        for (int d = 0; d < 6; ++d) {
            if (n == kNames[d]) return d;
        }
        return kNorth;
    };
    out.reserve(tmpl.jigsaws[palette].size());
    for (const std::uint32_t index : tmpl.jigsaws[palette]) {
        const TemplateBlock& b = tmpl.palettes[palette][index];
        const std::shared_ptr<const NbtTag> nbt = tmpl.nbtOf(palette, index);
        JigsawBlock j;
        j.pos = transformPos(b.at(), 0, rotation, {0, 0, 0});
        const std::string orientation(s.registry->get(s.rotated(b.state, rotation), "orientation"));
        const std::size_t cut = orientation.find('_');
        j.front = dirOf(cut == std::string::npos ? std::string_view("north") : std::string_view(orientation).substr(0, cut));
        j.top = dirOf(cut == std::string::npos ? std::string_view("up") : std::string_view(orientation).substr(cut + 1));
        const bool horizontal = dirOf(std::string(s.registry->get(b.state, "orientation")).substr(0, std::string(s.registry->get(b.state, "orientation")).find('_'))) >= 2;
        const std::string joint = nbt ? nbt->getString("joint") : std::string();
        j.rollable = joint == "rollable" ? true : joint == "aligned" ? false : !horizontal;
        if (nbt) {
            j.name = nbt->getString("name", "minecraft:empty");
            j.pool = nbt->getString("pool", "minecraft:empty");
            j.target = nbt->getString("target", "minecraft:empty");
            j.placementPriority = static_cast<int>(nbt->getInt("placement_priority"));
            j.selectionPriority = static_cast<int>(nbt->getInt("selection_priority"));
        } else {
            j.name = j.pool = j.target = "minecraft:empty";
        }
        out.push_back(std::move(j));
    }
    return out;
}

// CornerConstraint.test: every predicate's corner count within its range.
bool cornersFit(const PoolElement& element, const BoundingBox& box, StructureContext& context) {
    for (const PoolElement::Corners& k : element.corners) {
        int found = 0;
        for (const int y : {box.minY - k.padding, box.maxY + k.padding}) {
            const bool top = y == box.maxY + k.padding && box.minY - k.padding != y;
            if ((top ? 2 : 1) != (k.checked & (top ? 2 : 1))) continue;
            for (const int x : {box.minX - k.padding, box.maxX + k.padding}) {
                for (const int z : {box.minZ - k.padding, box.maxZ + k.padding}) {
                    const float d = context.finalDensity(x, y, z);
                    found += d >= k.min && d <= k.max ? 1 : 0;
                }
            }
        }
        if (found < k.required || found > k.atMost) return false;
    }
    return true;
}

std::shared_ptr<const PoolElement> elementOf(const StructureSystem::Impl& s, const JsonValue& v, int inheritedRigid) {
    auto e = std::make_shared<PoolElement>();
    const std::string type = v.find("element_type") ? stripNs(v.find("element_type")->text) : std::string();
    const auto rigidOf = [&]() {
        if (inheritedRigid >= 0) return inheritedRigid == 1;
        return v.find("projection") != nullptr && v.find("projection")->text == "rigid";
    };
    if (type == "empty_pool_element") return e;
    if (type == "single_pool_element" || type == "legacy_single_pool_element") {
        e->kind = PoolElement::Kind::Single;
        e->legacy = type == "legacy_single_pool_element";
        e->rigid = rigidOf();
        e->location = v.find("location") ? v.find("location")->text : std::string();
        e->tmpl = s.templateNamed(e->location);
        if (e->tmpl) {
            e->tmplSize = e->tmpl->size;
            for (std::size_t p = 0; p < e->tmpl->palettes.size(); ++p) {
                auto& byRotation = e->jigsawsAt.emplace_back();
                for (int rotation = 0; rotation < 4; ++rotation) byRotation[static_cast<std::size_t>(rotation)] = jigsawsOf(s, *e->tmpl, p, rotation);
            }
        }
        static const bool lowMemory = std::getenv("FALCON_LOW_MEM") != nullptr;
        if (lowMemory) e->tmpl.reset();  // (a pool's templates are a village's few MB; planning needs only the size and the jigsaw blocks)
        e->processors = s.processors(v.find("processors"));
        if (const JsonValue* list = v.find("corner_constraint"); list != nullptr && list->isArray()) {
            for (const JsonValue& c : list->items) {
                PoolElement::Corners k;
                const JsonValue* range = c.find("acceptable_density");
                const JsonValue* needed = c.find("required_corners");
                if (range == nullptr || needed == nullptr) continue;
                if (const JsonValue* x = range->find("min_inclusive")) (void)x->toFloat(k.min);
                if (const JsonValue* x = range->find("max_inclusive")) (void)x->toFloat(k.max);
                std::int32_t n = 0;
                if (needed->toInt(n)) k.required = k.atMost = n;  // (InclusiveRange's codec: one number is both ends)
                if (const JsonValue* x = needed->find("min_inclusive"); x != nullptr && x->toInt(n)) k.required = n;
                if (const JsonValue* x = needed->find("max_inclusive"); x != nullptr && x->toInt(n)) k.atMost = n;
                if (const JsonValue* x = c.find("padding"); x != nullptr && x->toInt(n)) k.padding = n;
                if (const JsonValue* x = c.find("corners")) k.checked = x->text == "bottom" ? 1 : x->text == "top" ? 2 : 3;
                // ponytail: density_function is taken to be the dimension's final_density, the only one the game's and these packs' pools name.
                e->corners.push_back(k);
            }
        }
        if (const JsonValue* o = v.find("override_liquid_settings")) e->waterlogOverride = o->text == "apply_waterlogging" ? 1 : o->text == "ignore_waterlogging" ? 0 : -1;
    } else if (type == "feature_pool_element") {
        e->kind = PoolElement::Kind::Feature;
        e->rigid = rigidOf();
        e->feature = v.find("feature") ? v.find("feature")->text : std::string();
    } else if (type == "list_pool_element") {
        e->kind = PoolElement::Kind::List;
        e->rigid = rigidOf();
        if (const JsonValue* list = v.find("elements"); list && list->isArray()) {
            for (const JsonValue& c : list->items) e->elements.push_back(elementOf(s, c, e->rigid ? 1 : 0));
        }
    }
    return e;
}

}  // namespace

std::shared_ptr<const Pool> poolNamed(const StructureSystem::Impl& s, const std::string& rawName) {
    const std::string name = rawName.find(':') == std::string::npos ? "minecraft:" + rawName : rawName;
    {
        std::lock_guard<std::mutex> lock(s.poolMutex);
        if (const auto it = s.pools.find(name); it != s.pools.end()) return it->second;
    }
    std::shared_ptr<Pool> pool;
    JsonValue v;
    std::string err;
    const std::string path = name.substr(name.find(':') + 1);
    if (worldgen::parseJsonFile(datapacks::in(s.dataDir / "data" / name.substr(0, name.find(':')) / "worldgen" / "template_pool", path), v, err)) {
        pool = std::make_shared<Pool>();
        if (const JsonValue* list = v.find("elements"); list && list->isArray()) {
            for (const JsonValue& entry : list->items) {
                const JsonValue* ev = entry.find("element");
                if (ev == nullptr) continue;
                const auto element = elementOf(s, *ev, -1);
                std::int32_t weight = 1;
                if (const JsonValue* w = entry.find("weight")) (void)w->toInt(weight);
                for (int i = 0; i < weight; ++i) pool->templates.push_back(element);
            }
        }
        pool->fallback = v.find("fallback") ? v.find("fallback")->text : std::string("minecraft:empty");
        int maxSize = 0;
        for (const auto& t : pool->templates) {
            if (t->kind != PoolElement::Kind::Empty) maxSize = std::max(maxSize, t->box({0, 0, 0}, 0).span()[1]);
        }
        pool->maxSize = maxSize;
    } else if (name == "minecraft:empty") {
        pool = std::make_shared<Pool>();
        pool->fallback = "minecraft:empty";
    }
    std::lock_guard<std::mutex> lock(s.poolMutex);
    return s.pools.emplace(name, pool).first->second;
}

// ---------------------------------------------------------------------------------------------------------------
// Elements

std::array<int, 3> PoolElement::size(int rotation) const {
    switch (kind) {
        case Kind::Single: {
            const bool turned = rotation == 1 || rotation == 3;
            return turned ? std::array<int, 3>{tmplSize[2], tmplSize[1], tmplSize[0]} : tmplSize;
        }
        case Kind::List: {
            std::array<int, 3> out{};
            for (const auto& e : elements) {
                const auto s = e->size(rotation);
                for (int i = 0; i < 3; ++i) out[static_cast<std::size_t>(i)] = std::max(out[static_cast<std::size_t>(i)], s[static_cast<std::size_t>(i)]);
            }
            return out;
        }
        default: return {0, 0, 0};
    }
}

BoundingBox PoolElement::box(const std::array<int, 3>& position, int rotation) const {
    switch (kind) {
        case Kind::Single: return templateBox(tmplSize, position, rotation, {0, 0, 0}, 0);
        case Kind::List: {
            bool first = true;
            BoundingBox out{position[0], position[1], position[2], position[0], position[1], position[2]};
            for (const auto& e : elements) {
                if (e->kind == Kind::Empty) continue;
                const BoundingBox b = e->box(position, rotation);
                if (first) out = b, first = false;
                else out.encapsulate(b);
            }
            return out;
        }
        default: return {position[0], position[1], position[2], position[0], position[1], position[2]};
    }
}

// The jigsaw blocks of an element placed at `position`, shuffled, then (stably) by selection priority, highest first.
std::vector<JigsawBlock> PoolElement::shuffledJigsaws(const StructureSystem::Impl& s, const std::array<int, 3>& position, int rotation, LegacyRandomSource& r) const {
    std::vector<JigsawBlock> out;
    if (kind == Kind::Feature) {
        JigsawBlock j;
        j.pos = position;
        j.front = kDown;
        j.top = kSouth;
        j.rollable = true;
        j.named = false;
        j.pool = j.target = "minecraft:empty";
        out.push_back(j);
        return out;
    }
    if (kind == Kind::List) return elements.empty() ? out : elements[0]->shuffledJigsaws(s, position, rotation, r);
    if (kind != Kind::Single || jigsawsAt.empty()) return out;  // (one entry a palette)
    const std::size_t palette = static_cast<std::size_t>(LegacyRandomSource(positionSeed(position[0], position[1], position[2])).nextInt(static_cast<int>(jigsawsAt.size())));
    for (const JigsawBlock& at : jigsawsAt[palette][static_cast<std::size_t>(rotation & 3)]) {
        JigsawBlock& j = out.emplace_back(at);
        for (int i = 0; i < 3; ++i) j.pos[static_cast<std::size_t>(i)] += position[static_cast<std::size_t>(i)];
    }
    for (int i = static_cast<int>(out.size()); i > 1; --i) std::swap(out[static_cast<std::size_t>(i - 1)], out[static_cast<std::size_t>(r.nextInt(i))]);
    std::stable_sort(out.begin(), out.end(), [](const JigsawBlock& a, const JigsawBlock& b) { return a.selectionPriority > b.selectionPriority; });
    return out;
}

// ---------------------------------------------------------------------------------------------------------------
// Placing a piece (PoolElementStructurePiece.place)

bool placeElement(const PieceWorld& w, const PoolElement& e, const std::array<int, 3>& position, int rotation, bool waterlogging, bool keepJigsaws) {
    const StructureSystem::Impl& s = w.s;
    switch (e.kind) {
        case PoolElement::Kind::Empty: return true;
        case PoolElement::Kind::Feature: return w.placeFeature != nullptr && (*w.placeFeature)(e.feature, w.random, position[0], position[1], position[2]);
        case PoolElement::Kind::List:
            for (const auto& c : e.elements) {
                if (!placeElement(w, *c, position, rotation, waterlogging, keepJigsaws)) return false;
            }
            return true;
        case PoolElement::Kind::Single: {
            TemplateSettings settings;
            settings.rotation = rotation;
            settings.box = w.chunkBox;
            settings.waterlogging = e.waterlogOverride >= 0 ? e.waterlogOverride == 1 : waterlogging;
            const auto ignore = [&](std::initializer_list<const char*> names) {
                auto p = std::make_shared<Processor>();
                p->kind = Processor::Kind::BlockIgnore;
                for (const char* n : names) p->ignore.push_back(s.blockIndex(n));
                return p;
            };
            if (!e.legacy) settings.processors.push_back(ignore({"structure_block"}));
            static const auto kReplace = [] {
                auto p = std::make_shared<Processor>();
                p->kind = Processor::Kind::JigsawReplacement;
                return p;
            }();
            if (!keepJigsaws) settings.processors.push_back(kReplace);
            if (e.processors) settings.processors.insert(settings.processors.end(), e.processors->begin(), e.processors->end());
            if (!e.rigid) {
                static const auto kGravity = [] {
                    auto p = std::make_shared<Processor>();
                    p->kind = Processor::Kind::Gravity;
                    p->offset = -1;
                    return p;
                }();
                settings.processors.push_back(kGravity);
            }
            if (e.legacy) settings.processors.push_back(ignore({"structure_block", "air"}));
            const std::shared_ptr<const StructureTemplate> tmpl = e.tmpl ? e.tmpl : s.templateNamed(e.location);
            settings.knownShape = true;
            return tmpl == nullptr || placeTemplate(w, *tmpl, position, settings, nullptr);
        }
    }
    return true;
}

void PoolPiece::postProcess(const PieceWorld& w) const { (void)placeElement(w, *element, position, rotation, waterlogging, keepJigsaws); }

// ---------------------------------------------------------------------------------------------------------------
// Laying it out (JigsawPlacement.addPieces)

namespace {

struct Free {
    BoundingBox container;
    std::vector<BoundingBox> removed;
    [[nodiscard]] bool fits(const BoundingBox& b) const {  // (the box shrunk by a quarter lies in the container less what is placed)
        if (b.minX < container.minX || b.minY < container.minY || b.minZ < container.minZ || b.maxX > container.maxX || b.maxY > container.maxY || b.maxZ > container.maxZ) return false;
        for (const BoundingBox& r : removed) {
            if (r.intersects(b)) return false;
        }
        return true;
    }
};

struct Layout {
    const StructureSystem::Impl& s;
    const JigsawDef& def;
    const std::map<std::string, std::string>& aliases;
    StructureContext& context;
    LegacyRandomSource& r;
    std::vector<std::unique_ptr<PoolPiece>>& pieces;
    struct Queued {
        std::size_t piece;
        std::shared_ptr<Free> free;
        int depth;
    };
    std::map<int, std::deque<Queued>> queue;  // by placement priority, highest first

    std::shared_ptr<const Pool> pool(const std::string& name) const {
        const auto it = aliases.find(name);
        return poolNamed(s, it != aliases.end() ? it->second : name);
    }

    void children(std::size_t source, const std::shared_ptr<Free>& contextFree, int depth) {
        const PoolPiece& src = *pieces[source];
        const auto element = src.element;
        const std::array<int, 3> srcPosition = src.position;
        const int srcRotation = src.rotation;
        const BoundingBox srcBox = src.box;
        const int srcGround = src.groundLevelDelta;
        const bool srcRigid = element->rigid;
        std::shared_ptr<Free> srcFree;
        const int srcY = srcBox.minY;
        const auto jigsaws = element->shuffledJigsaws(s, srcPosition, srcRotation, r);
        for (const JigsawBlock& jigsaw : jigsaws) {
            const int d = jigsaw.front;
            const std::array<int, 3> targetPos{jigsaw.pos[0] + kStep[d][0], jigsaw.pos[1] + kStep[d][1], jigsaw.pos[2] + kStep[d][2]};
            const int localY = jigsaw.pos[1] - srcY;
            int baseHeight = std::numeric_limits<int>::min();
            const auto targetPool = pool(jigsaw.pool);
            if (!targetPool || (targetPool->templates.empty() && jigsaw.pool != "minecraft:empty")) continue;
            const auto fallback = pool(targetPool->fallback);
            if (!fallback || (fallback->templates.empty() && targetPool->fallback != "minecraft:empty")) continue;
            std::shared_ptr<Free> childFree = contextFree;
            if (srcBox.isInside(targetPos[0], targetPos[1], targetPos[2])) {
                if (!srcFree) srcFree = std::make_shared<Free>(Free{srcBox, {}});
                childFree = srcFree;
            }
            // the candidates: the target pool's entries (by weight), shuffled, then the fallback's
            std::vector<std::shared_ptr<const PoolElement>> candidates;
            const auto addShuffled = [&](const Pool& p) {
                std::vector<std::shared_ptr<const PoolElement>> list = p.templates;
                for (int i = static_cast<int>(list.size()); i > 1; --i) std::swap(list[static_cast<std::size_t>(i - 1)], list[static_cast<std::size_t>(r.nextInt(i))]);
                candidates.insert(candidates.end(), list.begin(), list.end());
            };
            if (depth != def.maxDepth) addShuffled(*targetPool);
            addShuffled(*fallback);
            bool placed = false;
            for (const auto& target : candidates) {
                if (target->kind == PoolElement::Kind::Empty) break;
                std::array<int, 4> rotations{0, 1, 2, 3};
                for (int i = 4; i > 1; --i) std::swap(rotations[static_cast<std::size_t>(i - 1)], rotations[static_cast<std::size_t>(r.nextInt(i))]);
                for (const int rotation : rotations) {
                    const auto targetJigsaws = target->shuffledJigsaws(s, {0, 0, 0}, rotation, r);
                    const BoundingBox hackBox = target->box({0, 0, 0}, rotation);
                    int expandTo = 0;
                    if (def.useExpansionHack && hackBox.span()[1] <= 16) {
                        for (const JigsawBlock& tj : targetJigsaws) {
                            const int st = tj.front;
                            if (!hackBox.isInside(tj.pos[0] + kStep[st][0], tj.pos[1] + kStep[st][1], tj.pos[2] + kStep[st][2])) continue;
                            const auto child = pool(tj.pool);
                            const int childSize = child ? child->maxSize : 0;
                            const auto childFallback = child ? pool(child->fallback) : nullptr;
                            expandTo = std::max(expandTo, std::max(childSize, childFallback ? childFallback->maxSize : 0));
                        }
                    }
                    for (const JigsawBlock& tj : targetJigsaws) {
                        // JigsawBlock.canAttach
                        if (jigsaw.front != (tj.front ^ 1) || !(jigsaw.rollable || jigsaw.top == tj.top) || (tj.named && tj.name != jigsaw.target)) continue;
                        const std::array<int, 3> rawPosition{targetPos[0] - tj.pos[0], targetPos[1] - tj.pos[1], targetPos[2] - tj.pos[2]};
                        const BoundingBox rawBox = target->box(rawPosition, rotation);
                        const bool targetRigid = target->rigid;
                        const int targetLocalY = tj.pos[1];
                        const int deltaY = localY - targetLocalY + kStep[jigsaw.front][1];
                        int targetY = 0;
                        if (srcRigid && targetRigid) {
                            targetY = srcY + deltaY;
                        } else {
                            if (baseHeight == std::numeric_limits<int>::min()) baseHeight = context.baseHeight(jigsaw.pos[0], jigsaw.pos[2], false);
                            targetY = baseHeight - targetLocalY;
                        }
                        const int offset = targetY - rawBox.minY;
                        BoundingBox targetBox = rawBox.moved(0, offset, 0);
                        const std::array<int, 3> targetPosition{rawPosition[0], rawPosition[1] + offset, rawPosition[2]};
                        if (expandTo > 0) {
                            const int size = std::max(expandTo + 1, targetBox.maxY - targetBox.minY);
                            targetBox.maxY = std::max(targetBox.maxY, targetBox.minY + size);
                        }
                        if (!cornersFit(*target, targetBox, context) || !childFree->fits(targetBox)) continue;
                        childFree->removed.push_back(targetBox);
                        const int targetGround = targetRigid ? srcGround - deltaY : 1;
                        int junctionY = 0;
                        if (srcRigid) {
                            junctionY = srcY + localY;
                        } else if (targetRigid) {
                            junctionY = targetY + targetLocalY;
                        } else {
                            if (baseHeight == std::numeric_limits<int>::min()) baseHeight = context.baseHeight(jigsaw.pos[0], jigsaw.pos[2], false);
                            junctionY = baseHeight + deltaY / 2;
                        }
                        pieces[source]->junctions.push_back({targetPos[0], junctionY - localY + srcGround, targetPos[2], deltaY, targetRigid});
                        auto piece = std::make_unique<PoolPiece>();
                        piece->element = target;
                        piece->position = targetPosition;
                        piece->groundLevelDelta = targetGround;
                        piece->rotation = rotation;
                        piece->box = targetBox;
                        piece->waterlogging = def.waterlogging;
                        piece->keepJigsaws = def.keepJigsaws;
                        piece->junctions.push_back({jigsaw.pos[0], junctionY - targetLocalY + targetGround, jigsaw.pos[2], -deltaY, srcRigid});
                        pieces.push_back(std::move(piece));
                        if (depth < def.maxDepth) queue[jigsaw.placementPriority].push_back({pieces.size() - 1, childFree, depth + 1});
                        placed = true;
                        break;
                    }
                    if (placed) break;
                }
                if (placed) break;
            }
        }
    }
};

int sampleHeight(const JigsawHeight& h, LegacyRandomSource& r) {
    if (h.kind == 0 || h.lo > h.hi) return h.lo;
    return r.nextIntBetweenInclusive(h.lo, h.hi);
}

// JigsawStructure's pool aliases (PoolAliasBinding): direct, random and random_group, drawn from the start position.
void resolveAliases(const JsonValue& bindings, LegacyRandomSource& r, std::map<std::string, std::string>& out) {
    const auto weightedPick = [&](const JsonValue* list) -> const JsonValue* {
        if (list == nullptr || !list->isArray() || list->items.empty()) return nullptr;
        int total = 0;
        for (const JsonValue& e : list->items) {
            std::int32_t w = 1;
            if (const JsonValue* x = e.find("weight")) (void)x->toInt(w);
            total += w;
        }
        int i = r.nextInt(total);
        for (const JsonValue& e : list->items) {
            std::int32_t w = 1;
            if (const JsonValue* x = e.find("weight")) (void)x->toInt(w);
            i -= w;
            if (i < 0) return e.find("data");
        }
        return nullptr;
    };
    if (!bindings.isArray()) return;
    for (const JsonValue& b : bindings.items) {
        const std::string type = b.find("type") ? stripNs(b.find("type")->text) : std::string();
        const std::string alias = b.find("alias") ? b.find("alias")->text : std::string();
        if (type == "direct") {
            out[alias] = b.find("target") ? b.find("target")->text : std::string();
        } else if (type == "random") {
            if (const JsonValue* t = weightedPick(b.find("targets"))) out[alias] = t->text;
        } else if (type == "random_group") {
            if (const JsonValue* group = weightedPick(b.find("groups"))) resolveAliases(*group, r, out);
        }
    }
}

}  // namespace

bool jigsawStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                     StructureContext& context, StructureStart& start, std::array<int, 3>& stub, const std::array<int, 3>* at) {
    const JigsawDef& j = *def.jigsaw;
    const std::array<int, 3> origin = at != nullptr ? *at : std::array<int, 3>{chunkX * 16, sampleHeight(j.startHeight, r), chunkZ * 16};
    std::map<std::string, std::string> aliases;
    if (j.aliases.isArray() && !j.aliases.items.empty()) {
        const auto factory = LegacyRandomSource(s.seed).forkPositional();
        auto aliasRandom = factory->at(origin[0], origin[1], origin[2]);
        resolveAliases(j.aliases, static_cast<LegacyRandomSource&>(*aliasRandom), aliases);
    }
    const auto alias = [&](const std::string& n) {
        const auto it = aliases.find(n);
        return it != aliases.end() ? it->second : n;
    };
    const auto centerPool = poolNamed(s, alias(j.startPool));
    if (!centerPool || centerPool->templates.empty()) return false;
    const int rotation = r.nextInt(4);
    const auto element = centerPool->templates[static_cast<std::size_t>(r.nextInt(static_cast<int>(centerPool->templates.size())))];
    if (element->kind == PoolElement::Kind::Empty) return false;
    std::array<int, 3> anchored = origin;
    if (!j.startJigsaw.empty()) {
        bool found = false;
        for (const JigsawBlock& jb : element->shuffledJigsaws(s, origin, rotation, r)) {
            if (jb.name == j.startJigsaw) {
                anchored = jb.pos;
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    const std::array<int, 3> local{anchored[0] - origin[0], anchored[1] - origin[1], anchored[2] - origin[2]};
    const std::array<int, 3> adjusted{origin[0] - local[0], origin[1] - local[1], origin[2] - local[2]};
    auto center = std::make_unique<PoolPiece>();
    center->element = element;
    center->position = adjusted;
    center->rotation = rotation;
    center->box = element->box(adjusted, rotation);
    center->groundLevelDelta = 1;
    center->waterlogging = j.waterlogging;
    center->keepJigsaws = j.keepJigsaws;
    const BoundingBox b = center->box;
    const int cx = (b.maxX + b.minX) / 2, cz = (b.maxZ + b.minZ) / 2;
    const int bottom = j.projectTo < 0 ? adjusted[1] : origin[1] + context.baseHeight(cx, cz, j.projectTo == 1);
    const int dy = bottom - (b.minY + center->groundLevelDelta);
    center->position[1] += dy;
    center->box = center->box.moved(0, dy, 0);
    if ((j.paddingBottom != 0 || j.paddingTop != 0) && (center->box.minY < context.minY + j.paddingBottom || center->box.maxY > context.maxY - 1 - j.paddingTop)) return false;
    if (!cornersFit(*element, center->box, context)) return false;
    const int cy = bottom + local[1];
    stub = {cx, cy, cz};
    // (the structure's biome at the stub is checked before the rest is laid out: a start in another biome costs only its first piece)
    const BiomeId biome = context.noiseBiome(cx >> 2, cy >> 2, cz >> 2);
    if (!context.anyBiome && (biome >= def.biomes.size() || !def.biomes[biome])) return false;
    std::vector<std::unique_ptr<PoolPiece>> pieces;
    pieces.push_back(std::move(center));
    if (j.maxDepth > 0) {
        const int lowY = std::max(cy - j.maxVertical, context.minY + j.paddingBottom);
        const int highY = std::min(cy + j.maxVertical + 1, context.maxY - j.paddingTop);
        auto free = std::make_shared<Free>(Free{{cx - j.maxHorizontal, lowY, cz - j.maxHorizontal, cx + j.maxHorizontal, highY - 1, cz + j.maxHorizontal}, {pieces[0]->box}});
        Layout layout{s, j, aliases, context, r, pieces, {}};
        layout.children(0, free, 0);
        while (!layout.queue.empty()) {
            auto it = std::prev(layout.queue.end());
            const Layout::Queued q = it->second.front();
            it->second.pop_front();
            if (it->second.empty()) layout.queue.erase(it);
            layout.children(q.piece, q.free, q.depth);
        }
    } else {
        pieces.clear();  // (JigsawPlacement keeps no piece at size 0)
    }
    for (auto& p : pieces) start.pieces.push_back(std::move(p));
    return true;
}

}  // namespace sdetail

}  // namespace falcon
