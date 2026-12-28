// Structure templates (StructureTemplate, StructurePlaceSettings, the processors) and the structures made of a few template pieces:
// shipwrecks and igloos (docs/horizon-parity-gaps.md §1.5). Horizon is a behaviour reference only (LGPL).

#include "falcon/assets/resource_source.hpp"
#include "falcon/assets/data_packs.hpp"
#include "structure_templates.hpp"

#include "falcon/assets/snbt.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/old_names.hpp"
#include "falcon/worldgen/legacy_noise.hpp"

#include <deque>
#include <functional>
#include <mutex>
#include <cstdlib>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>

namespace falcon {

using worldgen::JsonValue;

// ---------------------------------------------------------------------------------------------------------------
// Files of older versions (falcon/world/old_names.hpp)

std::string currentBlockText(std::string text) {
    const std::size_t end = std::min(text.find('['), text.size());
    const std::string_view name(text.data(), end);
    if (name == "chain") return text.replace(0, end, "iron_chain");
    if (name == "grass") return text.replace(0, end, "short_grass");
    if (name == "grass_path") return text.replace(0, end, "dirt_path");
    if (name == "cauldron" && text.find("level=") != std::string::npos && text.find("level=0") == std::string::npos) return text.replace(0, end, "water_cauldron");
    return text;
}

void upgradeBlockEntity(NbtTag& nbt) {
    static constexpr const char* kColors[16] = {"white", "orange", "magenta", "light_blue", "yellow", "lime", "pink", "gray",
                                                "light_gray", "cyan", "purple", "blue", "brown", "green", "red", "black"};
    static constexpr std::pair<const char*, const char*> kPatterns[] = {
        {"b", "base"}, {"bl", "square_bottom_left"}, {"br", "square_bottom_right"}, {"tl", "square_top_left"}, {"tr", "square_top_right"},
        {"bs", "stripe_bottom"}, {"ts", "stripe_top"}, {"ls", "stripe_left"}, {"rs", "stripe_right"}, {"cs", "stripe_center"}, {"ms", "stripe_middle"},
        {"drs", "stripe_downright"}, {"dls", "stripe_downleft"}, {"ss", "small_stripes"}, {"cr", "cross"}, {"sc", "straight_cross"},
        {"bt", "triangle_bottom"}, {"tt", "triangle_top"}, {"bts", "triangles_bottom"}, {"tts", "triangles_top"}, {"ld", "diagonal_left"},
        {"rd", "diagonal_up_right"}, {"lud", "diagonal_up_left"}, {"rud", "diagonal_right"}, {"mc", "circle"}, {"mr", "rhombus"},
        {"vh", "half_vertical"}, {"hh", "half_horizontal"}, {"vhr", "half_vertical_right"}, {"hhb", "half_horizontal_bottom"}, {"bo", "border"},
        {"cbo", "curly_border"}, {"gra", "gradient"}, {"gru", "gradient_up"}, {"bri", "bricks"}, {"glb", "globe"}, {"cre", "creeper"},
        {"sku", "skull"}, {"flo", "flower"}, {"moj", "mojang"}, {"pig", "piglin"}};
    if (nbt.get("Text1") != nullptr && nbt.get("front_text") == nullptr) {  // (each line was a text component's JSON, which a line may still be here)
        std::vector<NbtTag> lines;
        for (const char* key : {"Text1", "Text2", "Text3", "Text4"}) lines.push_back(NbtTag::ofString(nbt.getString(key)));
        NbtTag front = NbtTag::compound();
        front.put("messages", NbtTag::ofList(std::move(lines))).put("color", NbtTag::ofString(nbt.getString("Color", "black"))).put("has_glowing_text", NbtTag::ofBool(nbt.getInt("GlowingText") != 0));
        std::erase_if(nbt.fields, [](const auto& f) { return f.first.rfind("Text", 0) == 0 || f.first == "Color" || f.first == "GlowingText"; });
        nbt.put("front_text", std::move(front));
    }
    if (const NbtTag* old = nbt.get("Patterns"); old != nullptr && nbt.get("patterns") == nullptr) {
        std::vector<NbtTag> list;
        for (const NbtTag& p : old->items) {
            for (const auto& [code, name] : kPatterns) {
                if (p.getString("Pattern") != code) continue;
                NbtTag now = NbtTag::compound();
                now.put("pattern", NbtTag::ofString(std::string("minecraft:") + name)).put("color", NbtTag::ofString(kColors[p.getInt("Color") & 15]));
                list.push_back(std::move(now));
            }
        }
        std::erase_if(nbt.fields, [](const auto& f) { return f.first == "Patterns"; });
        nbt.put("patterns", NbtTag::ofList(std::move(list)));
    }
    for (auto& [key, value] : nbt.fields) {
        if (key != "Items") continue;
        for (NbtTag& item : value.items) {
            if (item.get("Count") == nullptr) continue;
            const std::int64_t count = item.getInt("Count");
            std::erase_if(item.fields, [](const auto& f) { return f.first == "Count" || f.first == "tag"; });
            item.put("count", NbtTag::ofInteger(NbtTag::Type::Int, count));
        }
    }
}

NbtTag mergedNbt(NbtTag under, const NbtTag& over) {
    for (const auto& [key, value] : over.fields) {
        const NbtTag* old = under.get(key);
        const bool both = old != nullptr && old->type == NbtTag::Type::Compound && value.type == NbtTag::Type::Compound;
        under.put(key, both ? mergedNbt(*old, value) : value);
    }
    return under;
}

namespace {
// What a template's block entity holds that the player would see, for the game session to put in ("data:<snbt>"); empty: nothing.
std::string shownData(NbtTag nbt) {
    upgradeBlockEntity(nbt);
    bool any = false;
    if (const NbtTag* items = nbt.get("Items")) any = !items->items.empty();
    for (const char* key : {"patterns", "sherds"}) {
        if (const NbtTag* list = nbt.get(key)) any = any || !list->items.empty();
    }
    for (const char* side : {"front_text", "back_text"}) {
        const NbtTag* text = nbt.get(side);
        const NbtTag* lines = text != nullptr ? text->get("messages") : nullptr;
        for (std::size_t i = 0; lines != nullptr && i < lines->items.size(); ++i) {
            const NbtTag& line = lines->items[i];
            any = any || line.type != NbtTag::Type::String || !(line.text.empty() || line.text == "\"\"" || line.text == "{\"text\":\"\"}");
        }
    }
    if (!any) return {};
    std::erase_if(nbt.fields, [](const auto& f) { return f.first == "id" || f.first == "x" || f.first == "y" || f.first == "z"; });
    return "data:" + toSnbt(nbt);
}
}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Loading

std::shared_ptr<const StructureTemplate> StructureSystem::Impl::templateNamed(const std::string& name) const {
    {
        std::lock_guard<std::mutex> lock(templateMutex);
        if (const auto it = templates.find(name); it != templates.end()) {
            templateUse.splice(templateUse.end(), templateUse, it->second.use);
            return it->second.tmpl;
        }
    }
    // FALCON_LOW_MEM: one read at a time: a template's NBT tree is a few MB while it is turned into blocks, and several generation threads
    // reading at once took the Wii's last free memory (RD4 ended there at ~100 s).
    static const bool lowMemory = std::getenv("FALCON_LOW_MEM") != nullptr;
    static std::mutex oneAtATime;
    std::unique_lock<std::mutex> reading(oneAtATime, std::defer_lock);
    if (lowMemory) {
        reading.lock();
        std::lock_guard<std::mutex> lock(templateMutex);  // (another thread may have read it while this one waited)
        if (const auto it = templates.find(name); it != templates.end()) {
            templateUse.splice(templateUse.end(), templateUse, it->second.use);
            return it->second.tmpl;
        }
    }
    auto t = std::make_shared<StructureTemplate>();
    const std::size_t colon = name.find(':');
    const std::string ns = colon == std::string::npos ? "minecraft" : name.substr(0, colon);
    const std::string path = colon == std::string::npos ? name : name.substr(colon + 1);
    std::filesystem::path own;
    {
        std::lock_guard<std::mutex> lock(templateMutex);
        own = worldTemplates;
    }
    std::vector<unsigned char> bytes;
    if (auto file = own.empty() ? std::nullopt : readWholeFile(own / ns / "structures" / (path + ".nbt"))) {
        bytes = std::move(*file);
    } else if (const auto text = datapacks::read(dataDir / "data" / ns / "structure" / (path + ".nbt"))) {
        bytes.assign(text->begin(), text->end());
    }
    const auto ints = [](const NbtTag* list) {
        std::array<int, 3> out{};
        if (list != nullptr) {
            for (std::size_t i = 0; i < 3 && i < list->items.size(); ++i) out[i] = static_cast<int>(list->items[i].integer);
            for (std::size_t i = 0; i < 3 && i < list->numbers.size(); ++i) out[i] = static_cast<int>(list->numbers[i]);
        }
        return out;
    };
    struct Raw {
        std::array<int, 3> pos;
        int state;
        TemplateNbt nbt;
    };
    std::deque<Raw> raw;  // (no one big block of the fragmented heap)
    // The blocks are taken one by one as they are read: the list of them as NBT was ~0.5 KB a block (MBs for a big piece) on the Wii.
    const std::function<void(NbtTag&&)> eachBlock = [&](NbtTag&& b) {
        NbtTag* nbt = nullptr;
        for (auto& [key, value] : b.fields) {
            if (key == "nbt") nbt = &value;
        }
        TemplateNbt kept;
        if (nbt != nullptr) {
            auto bytes = std::make_shared<std::vector<unsigned char>>(serializeNbt(*nbt));
            bytes->shrink_to_fit();
            kept.bytes = std::move(bytes);
        }
        raw.push_back({ints(b.get("pos")), static_cast<int>(b.getInt("state")), std::move(kept)});
    };
    if (const auto root = parseNbt(bytes, "blocks", eachBlock)) {
        t->size = ints(root->get("size"));
        const auto loadPalette = [&](const NbtTag& states) {
            std::vector<Block> palette;
            for (const NbtTag& s : states.items) {
                // (this version writes "id" and "properties"; older files "Name" and "Properties")
                std::string text = stripNs(s.contains("id") ? s.getString("id") : s.getString("Name"));
                const NbtTag* props = s.contains("properties") ? s.get("properties") : s.get("Properties");
                if (props != nullptr && !props->fields.empty()) {
                    text += "[";
                    for (std::size_t i = 0; i < props->fields.size(); ++i) text += (i ? "," : "") + props->fields[i].first + "=" + props->fields[i].second.text;
                    text += "]";
                }
                const auto parsed = registry->parse(currentBlockText(std::move(text)));
                palette.push_back(parsed.value_or(Block::Air));
            }
            // Full blocks, then other blocks, then block entities, each from the bottom up: put into the list itself, as a second one of a big room
            // wanted 500 KB in one piece.
            const auto kindOf = [&](const Raw& r, Block state) -> std::size_t {
                return r.nbt.bytes ? 2 : stateId(state) < tables->fullBlock.size() && tables->fullBlock[stateId(state)] ? 0 : 1;
            };
            const auto stateOf = [&](const Raw& r) {
                return r.state >= 0 && static_cast<std::size_t>(r.state) < palette.size() ? palette[static_cast<std::size_t>(r.state)] : Block::Air;
            };
            const auto below = [](const auto& a, const auto& b) { return std::tie(a.pos[1], a.pos[0], a.pos[2]) < std::tie(b.pos[1], b.pos[0], b.pos[2]); };
            std::vector<TemplateBlock>& out = t->palettes.emplace_back();
            out.reserve(raw.size());
            std::vector<const Raw*> entities;
            for (std::size_t kind = 0; kind < 3; ++kind) {
                const auto first = static_cast<std::ptrdiff_t>(out.size());
                for (const Raw& r : raw) {
                    const Block state = stateOf(r);
                    if (kindOf(r, state) != kind) continue;
                    out.push_back({{static_cast<std::uint8_t>(r.pos[0]), static_cast<std::uint8_t>(r.pos[1]), static_cast<std::uint8_t>(r.pos[2])}, state});
                    if (kind == 2) entities.push_back(&r);
                }
                std::stable_sort(out.begin() + first, out.end(), below);
            }
            std::stable_sort(entities.begin(), entities.end(), [&](const Raw* a, const Raw* b) { return below(*a, *b); });
            std::vector<TemplateNbt>& nbts = t->nbts.emplace_back();
            for (const Raw* r : entities) nbts.push_back(r->nbt);
            out.shrink_to_fit();
        };
        if (const NbtTag* palettes = root->get("palettes")) {
            for (const NbtTag& p : palettes->items) loadPalette(p);
        } else if (const NbtTag* palette = root->get("palette")) {
            loadPalette(*palette);
        }
        if (const NbtTag* entities = root->get("entities")) {
            for (const NbtTag& e : entities->items) {
                const NbtTag* nbt = e.get("nbt");
                if (e.get("blockPos") == nullptr || nbt == nullptr) continue;
                t->entities.push_back({ints(e.get("blockPos")), std::make_shared<const NbtTag>(*nbt)});
            }
        }
        for (const std::vector<TemplateBlock>& palette : t->palettes) {
            std::vector<std::uint32_t>& found = t->jigsaws.emplace_back();
            for (std::size_t i = 0; i < palette.size(); ++i) {
                if (registry->type(palette[i].state).name == "jigsaw") found.push_back(static_cast<std::uint32_t>(i));
            }
        }
    }
    std::size_t kept = sizeof(StructureTemplate);
    for (std::size_t p = 0; p < t->palettes.size(); ++p) kept += t->palettes[p].size() * sizeof(TemplateBlock) + t->nbts[p].size() * 320 + t->jigsaws[p].size() * 4;
    kept += t->entities.size() * 256;  // (an NBT compound: roughly)
    std::lock_guard<std::mutex> lock(templateMutex);
    if (const auto it = templates.find(name); it != templates.end()) return it->second.tmpl;  // (another thread read it meanwhile)
    // FALCON_LOW_MEM: the most recently asked for, up to 1.6 MB (and any still held, by a fossil list, say): a village's pieces are placed chunk
    // by chunk and each is asked for again, and reading one is a few MB of NBT at once on the Wii: re-reading them (when only the last 48
    // were kept) left the heap in holes and a walk ran out of memory at ~200 s. Elsewhere all are kept.
    static const std::size_t budget = std::getenv("FALCON_LOW_MEM") != nullptr ? 1600u << 10 : SIZE_MAX;
    for (auto u = templateUse.begin(); u != templateUse.end() && templateBytes + kept > budget;) {
        const auto it = templates.find(*u);
        if (it->second.tmpl.use_count() > 1) {
            ++u;  // (in use: kept)
            continue;
        }
        templateBytes -= it->second.bytes;
        templates.erase(it);
        u = templateUse.erase(u);
    }
    templateUse.push_back(name);
    templateBytes += kept;
    return templates.emplace(name, KeptTemplate{std::move(t), kept, std::prev(templateUse.end())}).first->second.tmpl;
}

std::shared_ptr<const std::vector<bool>> StructureSystem::Impl::blockSet(const std::string& text) const {
    auto set = std::make_shared<std::vector<bool>>(registry->blocks().size(), false);
    if (!text.empty() && text[0] == '#') {
        const std::string tag = stripNs(text.substr(1));
        for (std::size_t i = 0; i < set->size(); ++i) (*set)[i] = tags->contains(tag, i);
    } else if (const auto i = registry->findBlock(stripNs(text))) {
        (*set)[static_cast<std::size_t>(*i)] = true;
    }
    return set;
}

namespace {

// A block state in a processor's file: a plain name, or "id" and "properties" ("Name" and "Properties" in older files).
Block jsonState(const StructureSystem::Impl& s, const JsonValue* v) {
    if (v == nullptr) return Block::Air;
    if (v->isString()) return s.block(stripNs(v->text));
    const JsonValue* id = v->find("id") != nullptr ? v->find("id") : v->find("Name");
    const JsonValue* props = v->find("properties") != nullptr ? v->find("properties") : v->find("Properties");
    std::string text = id != nullptr ? stripNs(id->text) : std::string();
    if (props != nullptr && props->isObject() && !props->members.empty()) {
        text += "[";
        for (std::size_t i = 0; i < props->members.size(); ++i) text += (i ? "," : "") + props->members[i].first + "=" + props->members[i].second.text;
        text += "]";
    }
    return s.block(text);
}

RuleTestDef ruleTest(const StructureSystem::Impl& s, const JsonValue* v) {
    RuleTestDef r;
    if (v == nullptr) return r;
    const std::string type = v->find("predicate_type") ? stripNs(v->find("predicate_type")->text) : std::string();
    if (const JsonValue* p = v->find("probability")) (void)p->toFloat(r.probability);
    if (type == "block_match" || type == "random_block_match") {
        r.kind = type == "block_match" ? RuleTestDef::Kind::Block : RuleTestDef::Kind::RandomBlock;
        r.block = v->find("block") ? s.registry->findBlock(stripNs(v->find("block")->text)).value_or(-1) : -1;
    } else if (type == "blockstate_match" || type == "random_blockstate_match") {
        r.kind = type == "blockstate_match" ? RuleTestDef::Kind::State : RuleTestDef::Kind::RandomState;
        r.state = jsonState(s, v->find("block_state"));
    } else if (type == "tag_match") {
        r.kind = RuleTestDef::Kind::Tag;
        r.tag = s.blockSet("#" + (v->find("tag") ? v->find("tag")->text : std::string()));
    }
    return r;
}

std::shared_ptr<const Processor> processorOf(const StructureSystem::Impl& s, const JsonValue& v) {
    auto p = std::make_shared<Processor>();
    const std::string type = v.find("processor_type") ? stripNs(v.find("processor_type")->text) : std::string();
    if (type == "rule") {
        p->kind = Processor::Kind::Rule;
        if (const JsonValue* rules = v.find("rules"); rules && rules->isArray()) {
            for (const JsonValue& r : rules->items) {
                ProcessorRule rule;
                rule.input = ruleTest(s, r.find("input_predicate"));
                rule.location = ruleTest(s, r.find("location_predicate"));
                if (const JsonValue* pos = r.find("position_predicate")) {
                    const std::string pt = pos->find("predicate_type") ? stripNs(pos->find("predicate_type")->text) : std::string();
                    if (pt == "linear_pos" || pt == "axis_aligned_linear_pos") {
                        rule.position.kind = pt == "linear_pos" ? PosRuleDef::Kind::Linear : PosRuleDef::Kind::AxisLinear;
                        if (const JsonValue* x = pos->find("min_chance")) (void)x->toFloat(rule.position.minChance);
                        if (const JsonValue* x = pos->find("max_chance")) (void)x->toFloat(rule.position.maxChance);
                        if (const JsonValue* x = pos->find("min_dist")) (void)x->toInt(rule.position.minDist);
                        if (const JsonValue* x = pos->find("max_dist")) (void)x->toInt(rule.position.maxDist);
                        const std::string axis = pos->find("axis") ? pos->find("axis")->text : std::string("y");
                        rule.position.axis = axis == "x" ? 0 : axis == "z" ? 2 : 1;
                    }
                }
                if (const JsonValue* out = r.find("output_state")) {
                    rule.output = jsonState(s, out);
                }
                if (const JsonValue* m = r.find("block_entity_modifier"); m && m->find("type")) {
                    rule.appendLoot = stripNs(m->find("type")->text) == "append_loot";
                    rule.clearData = stripNs(m->find("type")->text) == "clear";
                    if (const JsonValue* t = m->find("loot_table")) rule.lootTable = stripNs(t->text);
                    if (const JsonValue* d = m->find("data")) {  // (a compound, or one written as text)
                        if (auto tag = parseSnbt(d->isString() ? d->text : worldgen::jsonText(*d))) rule.append = std::make_shared<const NbtTag>(std::move(*tag));
                    }
                }
                p->rules.push_back(std::move(rule));
            }
        }
    } else if (type == "block_rot") {
        p->kind = Processor::Kind::BlockRot;
        if (const JsonValue* i = v.find("integrity")) (void)i->toFloat(p->integrity);
        if (const JsonValue* set = v.find("rottable_blocks")) p->set = s.blockSet(set->text);
    } else if (type == "protected_blocks") {
        p->kind = Processor::Kind::Protected;
        p->set = s.blockSet(v.find("value") ? v.find("value")->text : std::string());
    } else if (type == "block_ignore") {
        p->kind = Processor::Kind::BlockIgnore;
        if (const JsonValue* blocks = v.find("blocks"); blocks && blocks->isArray()) {
            for (const JsonValue& b : blocks->items) {
                const JsonValue* n = b.find("id") != nullptr ? b.find("id") : b.find("Name");
                p->ignore.push_back(s.registry->findBlock(stripNs(n ? n->text : b.text)).value_or(-1));
            }
        }
    } else if (type == "gravity") {
        p->kind = Processor::Kind::Gravity;
        p->oceanFloor = v.find("heightmap") && v.find("heightmap")->text == "OCEAN_FLOOR_WG";
        if (const JsonValue* o = v.find("offset")) (void)o->toInt(p->offset);
    } else if (type == "capped") {
        p->kind = Processor::Kind::Capped;
        if (const JsonValue* d = v.find("delegate")) p->delegate = processorOf(s, *d);
        if (const JsonValue* l = v.find("limit")) {
            if (l->isNumber()) {
                (void)l->toInt(p->limitMin);
                p->limitMax = p->limitMin;
            } else {
                if (const JsonValue* x = l->find("min_inclusive")) (void)x->toInt(p->limitMin);
                if (const JsonValue* x = l->find("max_inclusive")) (void)x->toInt(p->limitMax);
                if (const JsonValue* x = l->find("value")) (void)x->toInt(p->limitMin), p->limitMax = p->limitMin;
            }
        }
    } else if (type == "jigsaw_replacement") {
        p->kind = Processor::Kind::JigsawReplacement;
    } else if (type == "block_age") {
        p->kind = Processor::Kind::BlockAge;
        if (const JsonValue* m = v.find("mossiness")) (void)m->toFloat(p->integrity);
    } else if (type == "lava_submerged_block") {
        p->kind = Processor::Kind::LavaSubmerged;
    } else if (type == "blackstone_replace") {
        p->kind = Processor::Kind::BlackstoneReplace;
    }
    return p;
}

}  // namespace

std::shared_ptr<const ProcessorList> StructureSystem::Impl::processors(const JsonValue* v) const {
    if (v == nullptr) return std::make_shared<ProcessorList>();
    if (v->isString()) {
        const std::string name = v->text.find(':') == std::string::npos ? "minecraft:" + v->text : v->text;
        {
            std::lock_guard<std::mutex> lock(templateMutex);
            if (const auto it = processorLists.find(name); it != processorLists.end()) return it->second;
        }
        JsonValue file;
        std::string err;
        std::shared_ptr<const ProcessorList> list = std::make_shared<ProcessorList>();
        if (worldgen::parseJsonFile(dataDir / "data" / "minecraft" / "worldgen" / "processor_list" / (stripNs(name) + ".json"), file, err)) list = processors(&file);
        std::lock_guard<std::mutex> lock(templateMutex);
        return processorLists.emplace(name, list).first->second;
    }
    auto list = std::make_shared<ProcessorList>();
    const JsonValue* items = v->isArray() ? v : v->find("processors");
    if (items != nullptr && items->isArray()) {
        for (const JsonValue& e : items->items) list->push_back(processorOf(*this, e));
    }
    return list;
}

// ---------------------------------------------------------------------------------------------------------------
// Placing (StructureTemplate.placeInWorld)

namespace sdetail {

std::array<int, 3> transformPos(std::array<int, 3> p, int mirror, int rotation, const std::array<int, 3>& pivot) {
    if (mirror == 1) p[2] = -p[2];
    else if (mirror == 2) p[0] = -p[0];
    const int px = pivot[0], pz = pivot[2], x = p[0], z = p[2];
    switch (rotation) {
        case 3: return {px - pz + z, p[1], px + pz - x};
        case 1: return {px + pz - z, p[1], pz - px + x};
        case 2: return {px + px - x, p[1], pz + pz - z};
        default: return p;
    }
}

BoundingBox templateBox(const std::array<int, 3>& size, const std::array<int, 3>& position, int rotation, const std::array<int, 3>& pivot, int mirror) {
    const auto a = transformPos({0, 0, 0}, mirror, rotation, pivot);
    const auto b = transformPos({size[0] - 1, size[1] - 1, size[2] - 1}, mirror, rotation, pivot);
    return BoundingBox::fromCorners(a[0], a[1], a[2], b[0], b[1], b[2]).moved(position[0], position[1], position[2]);
}

namespace {

// settings.getRandom(pos): the settings' own random, or one seeded from the position.
struct SettingsRandom {
    WorldgenRandom* shared;
    LegacyRandomSource local;
    SettingsRandom(WorldgenRandom* s, const std::array<int, 3>& pos) : shared(s), local(s != nullptr ? 0 : positionSeed(pos[0], pos[1], pos[2])) {}
    float nextFloat() { return shared != nullptr ? shared->nextFloat() : local.nextFloat(); }
    int nextInt(int bound) { return shared != nullptr ? shared->nextInt(bound) : local.nextInt(bound); }
};

bool ruleTestHolds(const StructureSystem::Impl& s, const RuleTestDef& t, Block b, LegacyRandomSource& r) {
    const int block = static_cast<int>(s.registry->state(b).block);
    switch (t.kind) {
        case RuleTestDef::Kind::True: return true;
        case RuleTestDef::Kind::Block: return block == t.block;
        case RuleTestDef::Kind::State: return b == t.state;
        case RuleTestDef::Kind::Tag: return t.tag && static_cast<std::size_t>(block) < t.tag->size() && (*t.tag)[static_cast<std::size_t>(block)];
        case RuleTestDef::Kind::RandomBlock: return block == t.block && r.nextFloat() < t.probability;
        case RuleTestDef::Kind::RandomState: return b == t.state && r.nextFloat() < t.probability;
    }
    return false;
}

struct Info {
    std::array<int, 3> pos;
    Block state;
    std::shared_ptr<const NbtTag> nbt;
    bool lootSeed = false;  // a rule's append_loot gave it a loot table
    std::string lootTable;  // (which: a suspicious block's archaeology table)
};

// StructureProcessor.processBlock; false when the block is dropped.
bool processBlock(const PieceWorld& w, const Processor& p, const std::array<int, 3>& position, const std::array<int, 3>& relative, Info& info, WorldgenRandom* settingsRandom) {
    const StructureSystem::Impl& s = w.s;
    const int block = static_cast<int>(s.registry->state(info.state).block);
    switch (p.kind) {
        case Processor::Kind::Nop:
        case Processor::Kind::Capped: return true;
        case Processor::Kind::BlockIgnore: return std::find(p.ignore.begin(), p.ignore.end(), block) == p.ignore.end();
        case Processor::Kind::BlockRot: {
            const bool candidate = !p.set || (static_cast<std::size_t>(block) < p.set->size() && (*p.set)[static_cast<std::size_t>(block)]);
            if (!candidate) return true;
            SettingsRandom r(settingsRandom, info.pos);
            return r.nextFloat() <= p.integrity;
        }
        case Processor::Kind::Gravity: {
            const int h = w.region.storedHeight(p.oceanFloor ? Heightmap::OceanFloorWG : Heightmap::WorldSurfaceWG, info.pos[0], info.pos[2]) + p.offset;
            info.pos[1] = h + relative[1];
            return true;
        }
        case Processor::Kind::Protected: {
            const int there = static_cast<int>(s.registry->state(w.get(info.pos[0], info.pos[1], info.pos[2])).block);
            return !(p.set && static_cast<std::size_t>(there) < p.set->size() && (*p.set)[static_cast<std::size_t>(there)]);
        }
        case Processor::Kind::JigsawReplacement: {
            if (s.nameOf(info.state) != "jigsaw" || !info.nbt) return true;
            std::string text = info.nbt->getString("final_state", "minecraft:air");
            const auto state = s.registry->parse(currentBlockText(stripNs(text)));
            if (!state) return false;
            if (s.nameOf(*state) == "structure_void") return false;
            info.state = *state;
            info.nbt.reset();
            return true;
        }
        case Processor::Kind::LavaSubmerged: {
            if (s.nameOf(w.get(info.pos[0], info.pos[1], info.pos[2])) == "lava" && !(stateId(info.state) < s.tables->fullBlock.size() && s.tables->fullBlock[stateId(info.state)])) {
                info.state = s.block("lava");
            }
            return true;
        }
        case Processor::Kind::BlackstoneReplace: {
            static const std::pair<const char*, const char*> kMap[] = {
                {"cobblestone", "blackstone"}, {"mossy_cobblestone", "blackstone"}, {"stone", "polished_blackstone"}, {"stone_bricks", "polished_blackstone_bricks"},
                {"mossy_stone_bricks", "polished_blackstone_bricks"}, {"cobblestone_stairs", "blackstone_stairs"}, {"mossy_cobblestone_stairs", "blackstone_stairs"},
                {"stone_stairs", "polished_blackstone_stairs"}, {"stone_brick_stairs", "polished_blackstone_brick_stairs"},
                {"mossy_stone_brick_stairs", "polished_blackstone_brick_stairs"}, {"cobblestone_slab", "blackstone_slab"}, {"mossy_cobblestone_slab", "blackstone_slab"},
                {"smooth_stone_slab", "polished_blackstone_slab"}, {"stone_slab", "polished_blackstone_slab"}, {"stone_brick_slab", "polished_blackstone_brick_slab"},
                {"mossy_stone_brick_slab", "polished_blackstone_brick_slab"}, {"stone_brick_wall", "polished_blackstone_brick_wall"},
                {"mossy_stone_brick_wall", "polished_blackstone_brick_wall"}, {"cobblestone_wall", "blackstone_wall"}, {"mossy_cobblestone_wall", "blackstone_wall"},
                {"chiseled_stone_bricks", "chiseled_polished_blackstone"}, {"cracked_stone_bricks", "cracked_polished_blackstone_bricks"}, {"iron_bars", "iron_chain"}};
            const std::string& name = s.nameOf(info.state);
            for (const auto& [from, to] : kMap) {
                if (name != from) continue;
                Block out = s.block(to);
                for (const char* prop : {"facing", "half", "type"}) {
                    const std::string_view v = s.registry->get(info.state, prop);
                    if (!v.empty() && !s.registry->get(out, prop).empty()) out = s.registry->with(out, prop, v);
                }
                info.state = out;
                break;
            }
            return true;
        }
        case Processor::Kind::BlockAge: {
            const float mossiness = p.integrity;
            const std::string name = s.nameOf(info.state);
            SettingsRandom r(settingsRandom, info.pos);
            const auto withPropsOf = [&](const char* target) {
                Block out = s.block(target);
                for (const BlockProperty& prop : s.registry->type(info.state).properties) {
                    if (!s.registry->get(out, prop.name).empty()) out = s.registry->with(out, prop.name, s.registry->get(info.state, prop.name));
                }
                return out;
            };
            const auto randomStairs = [&](const char* target) {
                static const char* const kFacing[4] = {"north", "east", "south", "west"};
                const int f = r.nextInt(4);
                const int h = r.nextInt(2);
                return s.registry->with(s.registry->with(s.block(target), "facing", kFacing[f]), "half", h == 0 ? "top" : "bottom");
            };
            const auto pick = [&](const std::array<Block, 2>& non, const std::array<Block, 2>& mossy) {
                if (r.nextFloat() < mossiness) return mossy[static_cast<std::size_t>(r.nextInt(2))];
                return non[static_cast<std::size_t>(r.nextInt(2))];
            };
            const auto tagged = [&](const char* tag) { return s.tags->contains(tag, s.registry->state(info.state).block); };
            if (name == "stone_bricks" || name == "stone" || name == "chiseled_stone_bricks") {
                if (r.nextFloat() >= 0.5f) return true;
                const Block cracked = s.block("cracked_stone_bricks");
                const Block stairs = randomStairs("stone_brick_stairs");
                const Block mossyBricks = s.block("mossy_stone_bricks");
                const Block mossyStairs = randomStairs("mossy_stone_brick_stairs");
                info.state = pick({cracked, stairs}, {mossyBricks, mossyStairs});
            } else if (tagged("stairs")) {
                if (r.nextFloat() >= 0.5f) return true;
                info.state = pick({s.block("stone_slab"), s.block("stone_brick_slab")}, {withPropsOf("mossy_stone_brick_stairs"), s.block("mossy_stone_brick_slab")});
            } else if (tagged("slabs")) {
                if (r.nextFloat() < mossiness) info.state = withPropsOf("mossy_stone_brick_slab");
            } else if (tagged("walls")) {
                if (r.nextFloat() < mossiness) info.state = withPropsOf("mossy_stone_brick_wall");
            } else if (name == "obsidian") {
                if (r.nextFloat() < 0.15f) info.state = s.block("crying_obsidian");
            }
            return true;
        }
        case Processor::Kind::Rule: {
            LegacyRandomSource r(positionSeed(info.pos[0], info.pos[1], info.pos[2]));
            for (const ProcessorRule& rule : p.rules) {
                if (!ruleTestHolds(s, rule.input, info.state, r)) continue;
                if (!ruleTestHolds(s, rule.location, w.get(info.pos[0], info.pos[1], info.pos[2]), r)) continue;
                if (rule.position.kind != PosRuleDef::Kind::Always) {
                    int dist = 0;
                    if (rule.position.kind == PosRuleDef::Kind::Linear) {
                        for (int i = 0; i < 3; ++i) dist += std::abs(info.pos[static_cast<std::size_t>(i)] - w.reference[static_cast<std::size_t>(i)]);
                    } else {
                        const std::size_t a = static_cast<std::size_t>(rule.position.axis);
                        dist = static_cast<int>(std::fabs(static_cast<float>(info.pos[a] - w.reference[a])));
                    }
                    const float t = static_cast<float>(dist - rule.position.minDist) / static_cast<float>(rule.position.maxDist - rule.position.minDist);
                    const float chance = t < 0.0f ? rule.position.minChance : t > 1.0f ? rule.position.maxChance : rule.position.minChance + t * (rule.position.maxChance - rule.position.minChance);
                    if (!(r.nextFloat() <= chance)) continue;
                }
                info.state = rule.output;
                if (rule.appendLoot) (void)r.nextLong(), info.lootSeed = true, info.lootTable = rule.lootTable;  // (the loot seed, from the rule's random)
                if (rule.clearData) info.nbt.reset();
                if (rule.append) info.nbt = info.nbt ? std::make_shared<const NbtTag>(mergedNbt(*info.nbt, *rule.append)) : rule.append;
                return true;
            }
            (void)position;
            return true;
        }
    }
    return true;
}

}  // namespace

bool placeTemplate(const PieceWorld& w, const StructureTemplate& t, const std::array<int, 3>& position, const TemplateSettings& settings,
                   std::vector<std::pair<std::string, std::array<int, 3>>>* markers) {
    const StructureSystem::Impl& s = w.s;
    if (t.palettes.empty()) return false;
    std::size_t palette = 0;
    if (settings.random != nullptr) palette = static_cast<std::size_t>(settings.random->nextInt(static_cast<int>(t.palettes.size())));
    else palette = static_cast<std::size_t>(LegacyRandomSource(positionSeed(position[0], position[1], position[2])).nextInt(static_cast<int>(t.palettes.size())));
    const auto& blocks = t.palettes[palette];
    const auto& entityBlocks = t.nbts[palette];
    const std::size_t firstEntity = blocks.size() - entityBlocks.size();
    if (blocks.empty() || t.size[0] < 1 || t.size[1] < 1 || t.size[2] < 1) return false;

    // processBlockInfos
    bool whole = false;
    for (const auto& p : settings.processors) whole = whole || p->kind == Processor::Kind::Capped;
    // The blocks that are left: eight bytes each, in short pieces. As one list of Info (52 bytes a block) a large template asked for up to 416 KB in one
    // piece, which the Wii's heap often does not have, and the chunk was made again and again. What few blocks carry is beside them, by their place in the list.
    struct Placed {
        std::uint32_t block;  // in the palette: where it stands comes from there
        std::int16_t y;       // (Gravity moves a block up or down, nothing moves it sideways)
        Block state;
    };
    struct Extra {
        std::shared_ptr<const NbtTag> nbt;
        bool lootSeed = false;
        std::string lootTable;
    };
    std::deque<Placed> processed;
    std::map<std::size_t, Extra> extras;
    const auto placeOf = [&](std::size_t bi) {
        const auto rel = transformPos(blocks[bi].at(), settings.mirror, settings.rotation, settings.pivot);
        return std::array<int, 3>{rel[0] + position[0], rel[1] + position[1], rel[2] + position[2]};
    };
    const auto keepAt = [&](std::size_t i, std::size_t bi, Info&& info) {
        processed[i] = {static_cast<std::uint32_t>(bi), static_cast<std::int16_t>(info.pos[1]), info.state};
        if (info.nbt || info.lootSeed) extras[i] = {std::move(info.nbt), info.lootSeed, std::move(info.lootTable)};
        else extras.erase(i);
    };
    const auto infoAt = [&](std::size_t i) {
        Info info{placeOf(processed[i].block), processed[i].state, nullptr};
        info.pos[1] = processed[i].y;
        if (const auto e = extras.find(i); e != extras.end()) info.nbt = e->second.nbt, info.lootSeed = e->second.lootSeed, info.lootTable = e->second.lootTable;
        return info;
    };
    for (std::size_t bi = 0; bi < blocks.size(); ++bi) {
        const TemplateBlock& b = blocks[bi];
        const std::array<int, 3> bpos = b.at();
        Info info{placeOf(bi), b.state, nullptr};
        if (!whole && !settings.box.isInside(info.pos[0], info.pos[1], info.pos[2])) continue;
        if (bi >= firstEntity) info.nbt = entityBlocks[bi - firstEntity].read();
        bool keep = true;
        for (const auto& p : settings.processors) {
            keep = processBlock(w, *p, position, bpos, info, settings.random);
            if (!keep) break;
        }
        if (!keep) continue;
        processed.emplace_back();
        keepAt(processed.size() - 1, bi, std::move(info));
    }
    for (const auto& p : settings.processors) {  // CappedProcessor: the delegate on a few of the blocks, picked at random
        if (p->kind != Processor::Kind::Capped || !p->delegate || p->limitMax == 0 || processed.empty()) continue;
        const auto factory = LegacyRandomSource(s.seed).forkPositional();
        const auto r = factory->at(position[0], position[1], position[2]);
        const int max = std::min(p->limitMin == p->limitMax ? p->limitMin : r->nextIntBetweenInclusive(p->limitMin, p->limitMax), static_cast<int>(processed.size()));
        if (max < 1) continue;
        std::deque<std::uint32_t> indices(processed.size());
        for (std::size_t i = 0; i < indices.size(); ++i) indices[i] = static_cast<std::uint32_t>(i);
        for (std::size_t i = indices.size(); i > 1; --i) std::swap(indices[i - 1], indices[static_cast<std::size_t>(r->nextInt(static_cast<int>(i)))]);
        int replaced = 0;
        for (const std::size_t i : indices) {
            if (replaced >= max) break;
            const Info before = infoAt(i);
            const std::size_t bi = processed[i].block;
            Info altered = before;
            if (processBlock(w, *p->delegate, position, blocks[bi].at(), altered, settings.random) && (altered.state != before.state || altered.pos != before.pos)) {
                ++replaced;
                keepAt(i, bi, std::move(altered));
            }
        }
    }

    // the blocks
    const auto fluidSource = [&](Block b) { return s.waterSource(b) || (s.nameOf(b) == "lava" && s.registry->state(b).fluidLevel == 0); };
    std::vector<std::array<int, 3>> toFill, locked;
    for (std::size_t i = 0; i < processed.size(); ++i) {
        const Info info = infoAt(i);
        if (!settings.box.isInside(info.pos[0], info.pos[1], info.pos[2])) continue;
        const Block previous = w.get(info.pos[0], info.pos[1], info.pos[2]);
        const Block state = s.rotated(s.mirrored(info.state, settings.mirror), settings.rotation);
        w.set(info.pos[0], info.pos[1], info.pos[2], state);
        if (info.nbt && stateId(state) < s.tables->lootContainer.size() && s.tables->lootContainer[stateId(state)]) {  // (the chest's loot seed, from the piece's random)
            std::string table = info.nbt->getString("LootTable");
            if (table.rfind("minecraft:", 0) == 0) table.erase(0, 10);
            (void)w.random.nextLong();
            if (table.empty()) table = shownData(*info.nbt);  // (a chest with things of its own)
            if (!table.empty()) w.region.addLoot(info.pos[0], info.pos[1], info.pos[2], std::move(table));
        } else if (info.lootSeed && !info.lootTable.empty()) {  // (a suspicious block's table: brushing rolls it, GameSession::tickBrushing)
            w.region.addLoot(info.pos[0], info.pos[1], info.pos[2], "archaeology:" + info.lootTable);
        } else if (info.nbt && s.nameOf(state) == "trial_spawner") {  // (its config goes with the loot: "trial_spawner:<config>")
            std::string config = info.nbt->getString("normal_config");
            if (config.rfind("minecraft:", 0) == 0) config.erase(0, 10);
            if (!config.empty()) w.region.addLoot(info.pos[0], info.pos[1], info.pos[2], "trial_spawner:" + config);
        } else if (info.nbt && s.nameOf(state) == "vault") {  // (its config, when it is not the plain one)
            if (const NbtTag* config = info.nbt->get("config"); config != nullptr && !config->fields.empty()) w.region.addLoot(info.pos[0], info.pos[1], info.pos[2], "vault:" + toSnbt(*config));
        } else if (info.nbt && s.nameOf(state) == "spawner") {  // (a bastion's magma cubes, a mansion's spiders)
            if (const std::string id = spawnerMob(*info.nbt); !id.empty()) w.region.addLoot(info.pos[0], info.pos[1], info.pos[2], "spawner:" + id);
        } else if (info.nbt && s.nameOf(state).starts_with("suspicious_")) {  // (a loot table of the file's own)
            if (std::string table = stripNs(info.nbt->getString("LootTable")); !table.empty()) w.region.addLoot(info.pos[0], info.pos[1], info.pos[2], "archaeology:" + table);
        } else if (info.nbt) {  // (a sign's text, a banner's patterns, a pot's sherds)
            if (std::string data = shownData(*info.nbt); !data.empty()) w.region.addLoot(info.pos[0], info.pos[1], info.pos[2], std::move(data));
        }
        if (settings.waterlogging) {
            const bool wet = s.registry->get(state, "waterlogged") == "false";
            if ((s.nameOf(state) == "water" || s.nameOf(state) == "lava") && s.registry->state(state).fluidLevel == 0) {
                locked.push_back(info.pos);
            } else if (wet) {
                if (s.waterSource(previous)) w.set(info.pos[0], info.pos[1], info.pos[2], s.registry->with(state, "waterlogged", "true"));
                else if (!fluidSource(previous)) toFill.push_back(info.pos);
            }
        }
    }
    for (bool filled = true; filled && !toFill.empty();) {  // dry waterloggable blocks beside a water source fill from it
        filled = false;
        std::vector<std::array<int, 3>> remaining;
        for (const auto& p : toFill) {
            bool water = false;
            for (const auto& d : {std::array<int, 3>{0, 1, 0}, {0, 0, -1}, {1, 0, 0}, {0, 0, 1}, {-1, 0, 0}}) {
                const std::array<int, 3> n{p[0] + d[0], p[1] + d[1], p[2] + d[2]};
                if (fluidSource(w.get(n[0], n[1], n[2])) && std::find(locked.begin(), locked.end(), n) == locked.end()) {
                    water = s.waterSource(w.get(n[0], n[1], n[2]));
                    break;
                }
            }
            const Block here = w.get(p[0], p[1], p[2]);
            if (water && s.registry->get(here, "waterlogged") == "false") {
                w.set(p[0], p[1], p[2], s.registry->with(here, "waterlogged", "true"));
                filled = true;
            } else {
                remaining.push_back(p);
            }
        }
        toFill = std::move(remaining);
    }
    // The blocks beside the template and its own along that edge look at each other (updateShapeAtEdge), then every block of it at its neighbours once
    // more (Block.updateFromNeighbourShapes). ponytail: the second look only for what joins or turns a corner (fences, panes, walls, stairs).
    if (s.support != nullptr && !settings.knownShape) {
        const BlockSupport::Reader read = [&w](int x, int y, int z) { return w.get(x, y, z); };
        std::vector<std::array<int, 3>> placed;
        placed.reserve(processed.size());
        for (const Placed& p : processed) {
            const auto at = placeOf(p.block);
            if (settings.box.isInside(at[0], p.y, at[2])) placed.push_back({at[0], p.y, at[2]});
        }
        s.support->updateShapeAtEdge(placed, read, [&w](int x, int y, int z, Block b) { w.set(x, y, z, b); });
        for (const auto& at : placed) {
            const Block before = w.get(at[0], at[1], at[2]);
            if (!s.support->joins(before)) continue;
            if (const Block now = s.support->withConnections(before, at[0], at[1], at[2], read); now != before) w.set(at[0], at[1], at[2], now);
            const int lx = at[0] & 15, lz = at[2] & 15;
            if (lx == 0 || lx == 15 || lz == 0 || lz == 15) w.region.addBorderJoin(at[0], at[1], at[2]);
        }
    }
    // StructureTemplate.addEntitiesToWorld: each entity whose block is in the box. ponytail: it stands in the middle of its block (the game
    // keeps the exact position).
    for (const TemplateEntity& e : t.entities) {
        const auto rel = transformPos(e.pos, settings.mirror, settings.rotation, settings.pivot);
        const std::array<int, 3> pos{rel[0] + position[0], rel[1] + position[1], rel[2] + position[2]};
        if (settings.box.isInside(pos[0], pos[1], pos[2])) w.region.addEntity(pos[0], pos[1], pos[2], e.nbt);
    }

    if (markers != nullptr) {  // StructureTemplate.filterBlocks for data markers (the palette a position seed picks)
        const std::size_t markerPalette = static_cast<std::size_t>(LegacyRandomSource(positionSeed(position[0], position[1], position[2])).nextInt(static_cast<int>(t.palettes.size())));
        for (std::size_t bi = 0; bi < t.palettes[markerPalette].size(); ++bi) {
            const TemplateBlock& b = t.palettes[markerPalette][bi];
            if (s.nameOf(b.state) != "structure_block") continue;
            const std::shared_ptr<const NbtTag> nbt = t.nbtOf(markerPalette, bi);
            if (!nbt) continue;
            std::string mode = nbt->getString("mode");
            std::transform(mode.begin(), mode.end(), mode.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (mode != "data") continue;
            const auto rel = transformPos(b.at(), settings.mirror, settings.rotation, settings.pivot);
            const std::array<int, 3> pos{rel[0] + position[0], rel[1] + position[1], rel[2] + position[2]};
            if (settings.box.isInside(pos[0], pos[1], pos[2])) markers->emplace_back(nbt->getString("metadata"), pos);
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// The features that place templates (TemplateFeature, FossilFeature)

namespace {
struct PreparedFeature {
    bool fossil = false;
    // template
    std::vector<std::pair<std::shared_ptr<const StructureTemplate>, std::vector<int>>> templates;  // and the rotations allowed
    std::vector<int> weights;
    int totalWeight = 0;
    std::shared_ptr<const ProcessorList> processors;
    // fossil
    std::vector<std::pair<std::shared_ptr<const StructureTemplate>, std::shared_ptr<const StructureTemplate>>> fossils;  // the bones, their overlay
    std::shared_ptr<const ProcessorList> overlayProcessors;
    int maxEmptyCorners = 0;
};
int rotationNamed(const std::string& n) {
    return n == "clockwise_90" ? 1 : n == "180" || n == "clockwise_180" ? 2 : n == "counterclockwise_90" ? 3 : 0;
}
// Rotation.rotate for a horizontal direction: clockwise once per quarter turn.
int rotateDir(int d, int rotation) {
    for (int i = 0; i < rotation; ++i) d = clockwise(d);
    return d;
}
}  // namespace

}  // namespace sdetail

std::shared_ptr<const void> StructureSystem::prepareFeature(const JsonValue& v) const {
    using namespace sdetail;
    const Impl& s = *impl_;
    const std::string type = v.find("type") ? stripNs(v.find("type")->text) : std::string();
    auto f = std::make_shared<PreparedFeature>();
    if (type == "template") {
        if (const JsonValue* list = v.find("templates"); list && list->isArray()) {
            for (const JsonValue& e : list->items) {
                const JsonValue* data = e.find("data");
                const JsonValue* id = data != nullptr ? data->find("id") : nullptr;
                if (id == nullptr) return nullptr;
                std::vector<int> rotations;
                if (const JsonValue* rot = data->find("rotations"); rot && rot->isArray()) {
                    for (const JsonValue& r : rot->items) rotations.push_back(rotationNamed(r.text));
                } else {
                    rotations = {0, 1, 2, 3};
                }
                std::int32_t weight = 1;
                if (const JsonValue* w = e.find("weight")) (void)w->toInt(weight);
                f->templates.emplace_back(s.templateNamed(id->text), rotations);
                f->weights.push_back(weight);
                f->totalWeight += weight;
            }
        }
        f->processors = s.processors(v.find("processors"));
        if (f->totalWeight <= 0) return nullptr;
        return f;
    }
    if (type == "fossil") {
        f->fossil = true;
        const JsonValue* bones = v.find("fossil_structures");
        const JsonValue* overlays = v.find("overlay_structures");
        if (bones == nullptr || overlays == nullptr || !bones->isArray() || bones->items.size() != overlays->items.size() || bones->items.empty()) return nullptr;
        for (std::size_t i = 0; i < bones->items.size(); ++i) f->fossils.emplace_back(s.templateNamed(bones->items[i].text), s.templateNamed(overlays->items[i].text));
        f->processors = s.processors(v.find("fossil_processors"));
        f->overlayProcessors = s.processors(v.find("overlay_processors"));
        if (const JsonValue* m = v.find("max_empty_corners_allowed")) (void)m->toInt(f->maxEmptyCorners);
        return f;
    }
    return nullptr;
}

bool StructureSystem::placeFeature(const void* prepared, DecorationRegion& region, WorldgenRandom& random, int x, int y, int z) const {
    using namespace sdetail;
    if (prepared == nullptr) return false;
    const Impl& s = *impl_;
    const auto& f = *static_cast<const PreparedFeature*>(prepared);
    static const std::function<BiomeId(int, int, int)> kNoBiome = [](int, int, int) { return BiomeId{0}; };
    const int cx = region.chunkX(), cz = region.chunkZ();
    const BoundingBox around{cx * 16 - 16, kMinY, cz * 16 - 16, cx * 16 + 31, kMaxY - 1, cz * 16 + 31};  // (what the feature may write: the 3 x 3 chunks)
    const PieceWorld w{s, region, random, around, kNoBiome, {x, y, z}};
    if (!f.fossil) {  // TemplateFeature
        int i = random.nextInt(f.totalWeight);
        std::size_t pick = 0;
        for (; pick < f.weights.size(); ++pick) {
            i -= f.weights[pick];
            if (i < 0) break;
        }
        const auto& [tmpl, rotations] = f.templates[pick];
        const int rotation = rotations[static_cast<std::size_t>(random.nextInt(static_cast<int>(rotations.size())))];
        std::array<int, 3> pos{x, y, z};
        const int west = rotateDir(kWest, rotation), north = rotateDir(kNorth, rotation);
        for (int k = 0; k < 3; ++k) pos[static_cast<std::size_t>(k)] += kStep[west][k] * (tmpl->size[0] / 2);
        for (int k = 0; k < 3; ++k) pos[static_cast<std::size_t>(k)] += kStep[north][k] * (tmpl->size[2] / 2);
        TemplateSettings settings;
        settings.rotation = rotation;
        settings.box = around;
        settings.random = &random;
        if (f.processors) settings.processors = *f.processors;
        const PieceWorld at{s, region, random, around, kNoBiome, pos};
        return placeTemplate(at, *tmpl, pos, settings, nullptr);
    }
    // FossilFeature
    const int rotation = random.nextInt(4);
    const std::size_t index = static_cast<std::size_t>(random.nextInt(static_cast<int>(f.fossils.size())));
    const auto& [bones, overlay] = f.fossils[index];
    const int ox = x >> 4, oz = z >> 4;
    const BoundingBox bounds{ox * 16 - 16, kMinY, oz * 16 - 16, ox * 16 + 15 + 16, kMaxY - 1, oz * 16 + 15 + 16};
    const bool turned = rotation == 1 || rotation == 3;
    const int sizeX = turned ? bones->size[2] : bones->size[0], sizeZ = turned ? bones->size[0] : bones->size[2];
    const int lowX = x - sizeX / 2, lowZ = z - sizeZ / 2;
    int lowest = y;
    for (int dx = 0; dx < sizeX; ++dx) {
        for (int dz = 0; dz < sizeZ; ++dz) lowest = std::min(lowest, region.storedHeight(Heightmap::OceanFloorWG, lowX + dx, lowZ + dz));
    }
    const int drop = random.nextInt(10);
    const int fy = std::max(lowest - 15 - drop, kMinY + 10);
    // StructureTemplate.getZeroPositionWithTransform
    const int sx = bones->size[0] - 1, sz = bones->size[2] - 1;
    int tx = lowX, tz = lowZ;
    switch (rotation) {
        case 3: tz += sx; break;
        case 1: tx += sz; break;
        case 2: tx += sx, tz += sz; break;
        default: break;
    }
    const std::array<int, 3> target{tx, fy, tz};
    const BoundingBox b = templateBox(*bones, target, rotation, {0, 0, 0}, 0);
    int empty = 0;
    for (const int cxv : {b.minX, b.maxX}) {
        for (const int cyv : {b.minY, b.maxY}) {
            for (const int czv : {b.minZ, b.maxZ}) {
                const std::string& n = s.nameOf(region.get(cxv, cyv, czv));
                if (n == "air" || n == "cave_air" || n == "void_air" || n == "lava" || n == "water") ++empty;
            }
        }
    }
    if (empty > f.maxEmptyCorners) return false;
    for (int part = 0; part < 2; ++part) {
        TemplateSettings settings;
        settings.rotation = rotation;
        settings.box = bounds;
        settings.random = &random;
        const auto& list = part == 0 ? f.processors : f.overlayProcessors;
        if (list) settings.processors = *list;
        (void)placeTemplate(w, part == 0 ? *bones : *overlay, target, settings, nullptr);
    }
    return true;
}

namespace sdetail {

// ---------------------------------------------------------------------------------------------------------------
// Template pieces

void TemplatePiece::postProcess(const PieceWorld& w) const {
    const StructureSystem::Impl& s = w.s;
    TemplateSettings settings;
    settings.mirror = mirror;
    settings.rotation = rotation;
    settings.pivot = pivot;
    settings.box = w.chunkBox;
    settings.waterlogging = waterlogging;
    auto ignoreBlocks = std::make_shared<Processor>();
    ignoreBlocks->kind = Processor::Kind::BlockIgnore;
    for (const std::string& n : ignore) ignoreBlocks->ignore.push_back(s.blockIndex(n.c_str()));
    settings.processors.push_back(ignoreBlocks);
    for (const auto& p : extraProcessors) settings.processors.push_back(p);
    if (processorList) settings.processors.insert(settings.processors.end(), processorList->begin(), processorList->end());
    std::vector<std::pair<std::string, std::array<int, 3>>> markers;
    const PieceWorld& lw = w;
    switch (handler) {
        case Handler::Plain: {
            (void)placeTemplate(lw, *tmpl, position, settings, nullptr);
            break;
        }
        case Handler::Shipwreck: {
            int y = settledY;
            if (!tooBig) {
                const Heightmap h = beached ? Heightmap::WorldSurfaceWG : Heightmap::OceanFloorWG;
                int min = kMaxY, mean = 0;
                const int base = tmpl->size[0] * tmpl->size[2];
                if (base == 0) {
                    mean = w.region.storedHeight(h, position[0], position[2]);
                } else {
                    for (int x = position[0]; x < position[0] + tmpl->size[0]; ++x) {
                        for (int z = position[2]; z < position[2] + tmpl->size[2]; ++z) {
                            const int v = w.region.storedHeight(h, x, z);
                            mean += v;
                            min = std::min(min, v);
                        }
                    }
                    mean /= base;
                }
                // ponytail: the game draws the beached drop once, in the first chunk placed; Falcon in each chunk.
                y = beached ? min - tmpl->size[1] / 2 - w.random.nextInt(3) : mean;
            }
            if (!placeTemplate(lw, *tmpl, {position[0], y, position[2]}, settings, &markers)) break;
            for (const auto& [marker, pos] : markers) {
                const char* table = marker == "map_chest" ? "chests/shipwreck_map" : marker == "treasure_chest" ? "chests/shipwreck_treasure" : marker == "supply_chest" ? "chests/shipwreck_supply" : nullptr;
                if (table == nullptr) continue;
                const Block below = w.get(pos[0], pos[1] - 1, pos[2]);
                if (stateId(below) < s.tables->lootContainer.size() && s.tables->lootContainer[stateId(below)]) w.lootSeed(pos[0], pos[1] - 1, pos[2], table);
            }
            break;
        }
        case Handler::Igloo: {
            const std::array<int, 3> o = iglooOffset;
            const auto entrance = transformPos({3 - o[0], 0, -o[2]}, 0, rotation, pivot);
            const int height = w.region.storedHeight(Heightmap::WorldSurfaceWG, position[0] + entrance[0], position[2] + entrance[2]);
            const std::array<int, 3> at{position[0], position[1] + height - 90 - 1, position[2]};
            if (placeTemplate(lw, *tmpl, at, settings, &markers)) {
                for (const auto& [marker, pos] : markers) {
                    if (marker != "chest") continue;
                    w.set(pos[0], pos[1], pos[2], s.block("air"));
                    if (s.nameOf(w.get(pos[0], pos[1] - 1, pos[2])) == "chest") w.lootSeed(pos[0], pos[1] - 1, pos[2], "chests/igloo_chest");
                }
            }
            if (iglooTop) {
                const auto r = transformPos({3, 0, 5}, 0, rotation, pivot);
                const std::array<int, 3> trapdoor{at[0] + r[0], at[1] + r[1], at[2] + r[2]};
                const Block below = w.get(trapdoor[0], trapdoor[1] - 1, trapdoor[2]);
                if (!s.isAir(below) && s.nameOf(below) != "ladder") w.set(trapdoor[0], trapdoor[1], trapdoor[2], s.block("snow_block"));
            }
            break;
        }
        case Handler::OceanRuin: oceanRuinPostProcess(w, settings); break;
        case Handler::Mansion: {  // WoodlandMansionPiece.handleDataMarker: the chests (the mobs are not kept here)
            if (!placeTemplate(lw, *tmpl, position, settings, &markers)) break;
            for (const auto& [marker, pos] : markers) {
                if (marker.rfind("Chest", 0) == 0) {
                    int facing = kNorth;
                    if (marker != "Chest") {
                        facing = marker == "ChestWest" ? kWest : marker == "ChestEast" ? kEast : marker == "ChestSouth" ? kSouth : kNorth;
                        for (int i = 0; i < rotation; ++i) facing = clockwise(facing);
                    }
                    if (!w.chunkBox.isInside(pos[0], pos[1], pos[2]) || s.nameOf(w.get(pos[0], pos[1], pos[2])) == "chest") continue;
                    w.set(pos[0], pos[1], pos[2], s.registry->with(s.block("chest"), "facing", dirName(facing)));
                    w.lootSeed(pos[0], pos[1], pos[2], "chests/woodland_mansion");
                } else if (marker == "Mage" || marker == "Warrior" || marker == "Group of Allays") {
                    w.set(pos[0], pos[1], pos[2], s.block("air"));
                    if (w.chunkBox.isInside(pos[0], pos[1], pos[2])) {  // an evoker, a vindicator, or one to three allays
                        const int n = marker == "Group of Allays" ? 1 + static_cast<int>(positionSeed(pos[0], pos[1], pos[2]) & 0x7FFF) % 3 : 1;
                        for (int i = 0; i < n; ++i) {
                            auto nbt = std::make_shared<NbtTag>(NbtTag::compound());
                            nbt->put("id", NbtTag::ofString(marker == "Mage" ? "minecraft:evoker" : marker == "Warrior" ? "minecraft:vindicator" : "minecraft:allay"));
                            w.region.addEntity(pos[0], pos[1], pos[2], std::move(nbt));
                        }
                    }
                }
            }
            break;
        }
        case Handler::RuinedPortal: ruinedPortalPostProcess(w, settings); break;
        case Handler::EndCity: {  // EndCityPieces.EndCityPiece.handleDataMarker: the chests' loot, the shulkers and the ship's elytra
            if (!placeTemplate(lw, *tmpl, position, settings, &markers)) break;
            for (const auto& [marker, pos] : markers) {
                if (marker.rfind("Sentry", 0) == 0 && w.chunkBox.isInside(pos[0], pos[1], pos[2])) {  // a shulker sits there
                    auto nbt = std::make_shared<NbtTag>(NbtTag::compound());
                    nbt->put("id", NbtTag::ofString("minecraft:shulker"));
                    w.region.addEntity(pos[0], pos[1], pos[2], std::move(nbt));
                    continue;
                }
                if (marker.rfind("Elytra", 0) == 0 && w.chunkBox.isInside(pos[0], pos[1], pos[2])) {  // a ship's elytra, in a frame that looks south before the turn
                    constexpr int kFacing[4] = {4, 1, 5, 0};  // (block_render.hpp's Face, as the frames use: south, west, north, east)
                    auto nbt = std::make_shared<NbtTag>(NbtTag::compound());
                    nbt->put("id", NbtTag::ofString("minecraft:item_frame")).put("Item", NbtTag::ofString("elytra"));
                    nbt->put("face", NbtTag::ofInteger(NbtTag::Type::Byte, kFacing[static_cast<int>(rotation) & 3]));
                    w.region.addEntity(pos[0], pos[1], pos[2], std::move(nbt));
                    continue;
                }
                if (marker.rfind("Chest", 0) != 0 || !w.chunkBox.isInside(pos[0], pos[1] - 1, pos[2])) continue;
                if (s.tables->lootContainer[stateId(w.get(pos[0], pos[1] - 1, pos[2]))]) w.lootSeed(pos[0], pos[1] - 1, pos[2], "chests/end_city_treasure");
            }
            break;
        }
        case Handler::NetherFossil: {  // NetherFossilPieces.NetherFossilPiece.postProcess: the whole fossil, then maybe a dried ghast
            const BoundingBox fossil = templateBox(*tmpl, position, rotation, pivot, mirror);
            BoundingBox box = w.chunkBox;
            box.encapsulate(fossil);
            settings.box = box;
            (void)placeTemplate(lw, *tmpl, position, settings, nullptr);
            const auto c = fossil.center();
            const auto r = LegacyRandomSource(s.seed).forkPositional()->at(c[0], c[1], c[2]);
            if (r->nextFloat() < 0.5f) {
                const auto span = fossil.span();
                const int x = fossil.minX + r->nextInt(span[0]);
                const int z = fossil.minZ + r->nextInt(span[2]);
                if (s.isAir(w.get(x, fossil.minY, z)) && box.isInside(x, fossil.minY, z)) {
                    w.set(x, fossil.minY, z, s.rotated(s.block("dried_ghast"), r->nextInt(4)));
                }
            }
            break;
        }
    }
}

// OceanRuinPieces.OceanRuinPiece.postProcess: down to the floor under the water, then the chests and the drowned.
void TemplatePiece::oceanRuinPostProcess(const PieceWorld& w, const TemplateSettings& settings) const {
    const StructureSystem::Impl& s = w.s;
    std::array<int, 3> at{position[0], w.region.storedHeight(Heightmap::OceanFloorWG, position[0], position[2]), position[2]};
    const auto r = transformPos({tmpl->size[0] - 1, 0, tmpl->size[2] - 1}, 0, rotation, {0, 0, 0});
    const std::array<int, 3> corner{r[0] + at[0], r[1] + at[1], r[2] + at[2]};
    int minY = 512, area = 0;
    const int topY = at[1] - 1;
    const int iceTag = 0;
    (void)iceTag;
    for (int px = std::min(at[0], corner[0]); px <= std::max(at[0], corner[0]); ++px) {
        for (int pz = std::min(at[2], corner[2]); pz <= std::max(at[2], corner[2]); ++pz) {
            int floor = at[1] - 1;
            for (;;) {
                const Block b = w.get(px, floor, pz);
                const bool ice = s.tags->contains("ice", s.registry->state(b).block);
                const bool open = s.isAir(b) || s.registry->state(b).has(kStateWater) || ice;
                if (!(open && floor > kMinY + 1)) break;
                --floor;
            }
            minY = std::min(minY, floor);
            if (floor < topY - 2) ++area;
        }
    }
    const int width = std::abs(at[0] - corner[0]);
    if (topY - minY > 2 && area > width - 2) at[1] = minY + 1;
    std::vector<std::pair<std::string, std::array<int, 3>>> markers;
    if (!placeTemplate(w, *tmpl, at, settings, &markers)) return;
    for (const auto& [marker, pos] : markers) {
        if (marker == "chest") {
            const bool water = s.registry->state(w.get(pos[0], pos[1], pos[2])).has(kStateWater);
            w.set(pos[0], pos[1], pos[2], s.block(water ? "chest[waterlogged=true]" : "chest[waterlogged=false]"));
            w.lootSeed(pos[0], pos[1], pos[2], large ? "chests/underwater_ruin_big" : "chests/underwater_ruin_small");
        } else if (marker == "drowned") {
            w.set(pos[0], pos[1], pos[2], s.block(pos[1] > 63 ? "air" : "water"));
            if (w.chunkBox.isInside(pos[0], pos[1], pos[2])) {
                auto nbt = std::make_shared<NbtTag>(NbtTag::compound());
                nbt->put("id", NbtTag::ofString("minecraft:drowned"));
                w.region.addEntity(pos[0], pos[1], pos[2], std::move(nbt));
            }
        }
    }
}

// RuinedPortalPiece.postProcess: from the chunk holding the portal's middle, the portal and the netherrack round it.
void TemplatePiece::ruinedPortalPostProcess(const PieceWorld& w, const TemplateSettings& base) const {
    const StructureSystem::Impl& s = w.s;
    const BoundingBox& b = box;
    const auto center = b.center();
    if (!w.chunkBox.isInside(center[0], center[1], center[2])) return;
    BoundingBox reach = w.chunkBox;
    reach.encapsulate(b);
    TemplateSettings settings = base;
    settings.box = reach;
    (void)placeTemplate(w, *tmpl, position, settings, nullptr);
    const bool oceanFloor = portal.placement == 2;
    const bool follow = portal.placement == 0 || portal.placement == 2;
    const auto replaceable = [&](Block st) {
        const std::string& n = s.nameOf(st);
        return n != "air" && n != "obsidian" && !s.tags->contains("features_cannot_replace", s.registry->state(st).block) && (portal.placement == 5 || n != "lava");
    };
    const auto netherrackOrMagma = [&](int x, int y, int z) {
        if (!replaceable(w.get(x, y, z))) return;
        const bool magma = !cold && w.random.nextFloat() < 0.07f;
        w.set(x, y, z, s.block(magma ? "magma_block" : "netherrack"));
    };
    const auto dripColumn = [&](int x, int y, int z) {
        netherrackOrMagma(x, y, z);
        for (int left = 8; left > 0 && w.random.nextFloat() < 0.5f; --left) netherrackOrMagma(x, --y, z);
    };
    const auto leavesAbove = [&](int x, int y, int z) {
        if (w.random.nextFloat() < 0.5f && s.nameOf(w.get(x, y, z)) == "netherrack" && s.isAir(w.get(x, y + 1, z))) {
            w.set(x, y + 1, z, s.block("jungle_leaves[persistent=true]"));
        }
    };
    static constexpr float kByDistance[14] = {1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.9f, 0.9f, 0.8f, 0.7f, 0.6f, 0.4f, 0.2f};
    constexpr int kMax = 14;
    const auto span = b.span();
    const int adjustment = w.random.nextInt(std::max(1, 8 - (span[0] + span[2]) / 2 / 2));
    for (int x = center[0] - kMax; x <= center[0] + kMax; ++x) {
        for (int z = center[2] - kMax; z <= center[2] + kMax; ++z) {
            const int adjusted = std::max(0, std::abs(x - center[0]) + std::abs(z - center[2]) + adjustment);
            if (adjusted >= kMax) continue;
            if (!(w.random.nextDouble() < static_cast<double>(kByDistance[adjusted]))) continue;
            const int surface = w.region.storedHeight(oceanFloor ? Heightmap::OceanFloorWG : Heightmap::WorldSurfaceWG, x, z) - 1;
            const int y = follow ? surface : std::min(b.minY, surface);
            if (std::abs(y - b.minY) <= 3 && replaceable(w.get(x, y, z))) {
                netherrackOrMagma(x, y, z);
                if (portal.overgrown) leavesAbove(x, y, z);
                dripColumn(x, y - 1, z);
            }
        }
    }
    for (int x = b.minX + 1; x < b.maxX; ++x) {
        for (int z = b.minZ + 1; z < b.maxZ; ++z) {
            if (s.nameOf(w.get(x, b.minY, z)) == "netherrack") dripColumn(x, b.minY - 1, z);
        }
    }
    if (portal.vines || portal.overgrown) {
        for (int z = b.minZ; z <= b.maxZ; ++z) {
            for (int y = b.minY; y <= b.maxY; ++y) {
                for (int x = b.minX; x <= b.maxX; ++x) {
                    if (portal.vines) {
                        const Block st = w.get(x, y, z);
                        if (!s.isAir(st) && s.nameOf(st) != "vine") {
                            const int d = kHorizontalDirs[w.random.nextInt(4)];
                            const int nx = x + kStep[d][0], nz = z + kStep[d][2];
                            if (s.isAir(w.get(nx, y, nz)) && s.fullFace(st, d)) w.set(nx, y, nz, s.registry->with(s.block("vine"), dirName(d ^ 1), "true"));
                        }
                    }
                    if (portal.overgrown) leavesAbove(x, y, z);
                }
            }
        }
    }
}

std::unique_ptr<TemplatePiece> makeTemplatePiece(const StructureSystem::Impl& s, const char* type, const std::string& name, const std::array<int, 3>& position, int rotation,
                                                 int mirror, const std::array<int, 3>& pivot) {
    auto p = std::make_unique<TemplatePiece>();
    p->type = type;
    p->templateName = name;
    p->tmpl = s.templateNamed(name);
    p->position = position;
    p->rotation = rotation;
    p->mirror = mirror;
    p->pivot = pivot;
    p->box = templateBox(*p->tmpl, position, rotation, pivot, mirror);
    return p;
}

// Shipwrecks (ShipwreckStructure, ShipwreckPieces) and igloos (IglooStructure, IglooPieces).
bool templateStructure(const StructureSystem::Impl& s, const StructureSystem::Impl::Structure& def, int chunkX, int chunkZ, LegacyRandomSource& r,
                       StructureContext& context, StructureStart& start, std::array<int, 3>& stub) {
    using Kind = StructureSystem::Impl::Kind;
    const int cx = chunkX * 16 + 8, cz = chunkZ * 16 + 8;
    if (def.kind == Kind::NetherFossil) {  // NetherFossilStructure.findGenerationPoint
        const int x = chunkX * 16 + r.nextInt(16);
        const int z = chunkZ * 16 + r.nextInt(16);
        const auto anchor = [&](const std::pair<int, int>& a) { return a.first == 0 ? a.second : a.first == 1 ? context.minY + a.second : context.maxY - 1 - a.second; };
        const int lo = anchor(def.height[0]), hi = anchor(def.height[1]);
        int y = lo > hi ? lo : r.nextInt(hi - lo + 1) + lo;
        // down to the first air block above a sturdy one (the noise column: solid blocks only)
        while (y > context.seaLevel) {
            const bool air = !context.baseSolid(x, y, z, false);
            --y;
            if (air && context.baseSolid(x, y, z, true)) break;
        }
        if (y <= context.seaLevel) return false;
        stub = {x, y, z};
        const int rotation = r.nextInt(4);
        const std::string name = "minecraft:nether_fossils/fossil_" + std::to_string(r.nextInt(14) + 1);
        auto piece = makeTemplatePiece(s, "minecraft:nefos", name, {x, y, z}, rotation, 0, {0, 0, 0});
        piece->handler = TemplatePiece::Handler::NetherFossil;
        piece->ignore = {"structure_block", "air"};
        start.pieces.push_back(std::move(piece));
        return true;
    }
    if (def.kind == Kind::Shipwreck) {
        stub = {cx, context.baseHeight(cx, cz, !def.beached) - 1, cz};
        const int rotation = r.nextInt(4);
        static const char* const kBeached[] = {"with_mast", "sideways_full", "sideways_fronthalf", "sideways_backhalf", "rightsideup_full", "rightsideup_fronthalf",
                                               "rightsideup_backhalf", "with_mast_degraded", "rightsideup_full_degraded", "rightsideup_fronthalf_degraded",
                                               "rightsideup_backhalf_degraded"};
        static const char* const kOcean[] = {"with_mast", "upsidedown_full", "upsidedown_fronthalf", "upsidedown_backhalf", "sideways_full", "sideways_fronthalf",
                                             "sideways_backhalf", "rightsideup_full", "rightsideup_fronthalf", "rightsideup_backhalf", "with_mast_degraded",
                                             "upsidedown_full_degraded", "upsidedown_fronthalf_degraded", "upsidedown_backhalf_degraded", "sideways_full_degraded",
                                             "sideways_fronthalf_degraded", "sideways_backhalf_degraded", "rightsideup_full_degraded", "rightsideup_fronthalf_degraded",
                                             "rightsideup_backhalf_degraded"};
        const char* name = def.beached ? kBeached[r.nextInt(static_cast<int>(std::size(kBeached)))] : kOcean[r.nextInt(static_cast<int>(std::size(kOcean)))];
        auto piece = makeTemplatePiece(s, "minecraft:shipwreck", std::string("minecraft:shipwreck/") + name, {chunkX * 16, 90, chunkZ * 16}, rotation, 0, {4, 0, 15});
        piece->handler = TemplatePiece::Handler::Shipwreck;
        piece->beached = def.beached;
        piece->ignore = {"structure_block", "air"};
        piece->tooBig = piece->tmpl->size[0] > 32 || piece->tmpl->size[1] > 32;
        if (piece->tooBig) {  // ShipwreckStructure: a big wreck settles by the plain terrain at its box's corners
            const BoundingBox& b = piece->box;
            const int sx = b.span()[0], sz = b.span()[2];
            const int h[4] = {context.baseHeight(b.minX, b.minZ, false) - 1, context.baseHeight(b.minX, b.minZ + sz, false) - 1,
                              context.baseHeight(b.minX + sx, b.minZ, false) - 1, context.baseHeight(b.minX + sx, b.minZ + sz, false) - 1};
            if (def.beached) piece->settledY = *std::min_element(h, h + 4) - piece->tmpl->size[1] / 2 - r.nextInt(3);
            else piece->settledY = (h[0] + h[1] + h[2] + h[3]) / 4;
        }
        start.pieces.push_back(std::move(piece));
        return true;
    }
    if (def.kind == Kind::OceanRuin) {
        stub = {cx, context.baseHeight(cx, cz, true) - 1, cz};
        const int rotation = r.nextInt(4);
        const auto nextBetween = [&r](int lo, int hi) { return lo >= hi ? lo : r.nextInt(hi - lo + 1) + lo; };
        const auto processors = [&](float integrity) {
            auto list = std::make_shared<ProcessorList>();
            auto rot = std::make_shared<Processor>();
            rot->kind = Processor::Kind::BlockRot;
            rot->integrity = integrity;
            list->push_back(rot);
            auto ignore = std::make_shared<Processor>();
            ignore->kind = Processor::Kind::BlockIgnore;
            ignore->ignore = {s.blockIndex("structure_block"), s.blockIndex("air")};
            list->push_back(ignore);
            auto rule = std::make_shared<Processor>();
            rule->kind = Processor::Kind::Rule;
            ProcessorRule pr;
            pr.input.kind = RuleTestDef::Kind::Block;
            pr.input.block = s.blockIndex(def.warm ? "sand" : "gravel");
            pr.output = s.block(def.warm ? "suspicious_sand" : "suspicious_gravel");
            pr.appendLoot = true;
            pr.lootTable = def.warm ? "archaeology/ocean_ruin_warm" : "archaeology/ocean_ruin_cold";
            rule->rules.push_back(pr);
            auto capped = std::make_shared<Processor>();
            capped->kind = Processor::Kind::Capped;
            capped->delegate = rule;
            capped->limitMin = capped->limitMax = 5;
            list->push_back(capped);
            return list;
        };
        const auto add = [&](const std::array<int, 3>& pos, int rot, bool isLarge, float integrity) {
            const auto piece = [&](const std::string& name, float in) {
                auto p = makeTemplatePiece(s, "minecraft:orp", "minecraft:underwater_ruin/" + name, pos, rot, 0, {0, 0, 0});
                p->handler = TemplatePiece::Handler::OceanRuin;
                p->processorList = processors(in);
                p->large = isLarge;
                start.pieces.push_back(std::move(p));
            };
            if (def.warm) {
                static const char* const kWarm[] = {"warm_1", "warm_2", "warm_3", "warm_4", "warm_5", "warm_6", "warm_7", "warm_8"};
                static const char* const kBigWarm[] = {"big_warm_4", "big_warm_5", "big_warm_6", "big_warm_7"};
                piece(isLarge ? kBigWarm[r.nextInt(4)] : kWarm[r.nextInt(8)], integrity);
                return;
            }
            static const char* const kBrick[] = {"brick_1", "brick_2", "brick_3", "brick_4", "brick_5", "brick_6", "brick_7", "brick_8"};
            static const char* const kCracked[] = {"cracked_1", "cracked_2", "cracked_3", "cracked_4", "cracked_5", "cracked_6", "cracked_7", "cracked_8"};
            static const char* const kMossy[] = {"mossy_1", "mossy_2", "mossy_3", "mossy_4", "mossy_5", "mossy_6", "mossy_7", "mossy_8"};
            static const char* const kBigBrick[] = {"big_brick_1", "big_brick_2", "big_brick_3", "big_brick_8"};
            static const char* const kBigCracked[] = {"big_cracked_1", "big_cracked_2", "big_cracked_3", "big_cracked_8"};
            static const char* const kBigMossy[] = {"big_mossy_1", "big_mossy_2", "big_mossy_3", "big_mossy_8"};
            const int i = r.nextInt(isLarge ? 4 : 8);
            piece(isLarge ? kBigBrick[i] : kBrick[i], integrity);
            piece(isLarge ? kBigCracked[i] : kCracked[i], 0.7f);
            piece(isLarge ? kBigMossy[i] : kMossy[i], 0.5f);
        };
        const std::array<int, 3> position{chunkX * 16, 90, chunkZ * 16};
        const bool isLarge = r.nextFloat() <= def.largeProbability;
        add(position, rotation, isLarge, isLarge ? 0.9f : 0.8f);
        if (isLarge && r.nextFloat() <= def.clusterProbability) {  // OceanRuinPieces.addClusterRuins
            const auto c = transformPos({15, 0, 15}, 0, rotation, {0, 0, 0});
            const std::array<int, 3> corner{c[0] + position[0], c[1] + 90, c[2] + position[2]};
            const BoundingBox parentBox = BoundingBox::fromCorners(position[0], 90, position[2], corner[0], corner[1], corner[2]);
            const int ox = std::min(position[0], corner[0]), oz = std::min(position[2], corner[2]);
            static constexpr int kSpots[8][6] = {{-16, 1, 8, 16, 1, 7}, {-16, 1, 8, 0, 1, 7}, {-16, 1, 8, -16, 4, 8}, {0, 1, 7, 16, 1, 7},
                                                 {0, 1, 7, -16, 4, 6},  {16, 1, 7, 16, 3, 8}, {16, 1, 7, 0, 1, 7},   {16, 1, 7, -16, 4, 8}};
            std::vector<std::array<int, 3>> all;
            for (const auto& k : kSpots) {
                const int x = ox + k[0] + nextBetween(k[1], k[2]);
                const int z = oz + k[3] + nextBetween(k[4], k[5]);
                all.push_back({x, 90, z});
            }
            const int ruins = nextBetween(4, 8);
            for (int i = 0; i < ruins; ++i) {
                if (all.empty()) continue;
                const std::size_t index = static_cast<std::size_t>(r.nextInt(static_cast<int>(all.size())));
                const std::array<int, 3> pos = all[index];
                all.erase(all.begin() + static_cast<std::ptrdiff_t>(index));
                const int nextRotation = r.nextInt(4);
                const auto e = transformPos({5, 0, 6}, 0, nextRotation, {0, 0, 0});
                if (!BoundingBox::fromCorners(pos[0], pos[1], pos[2], e[0] + pos[0], e[1] + pos[1], e[2] + pos[2]).intersects(parentBox)) add(pos, nextRotation, false, 0.8f);
            }
        }
        return true;
    }
    if (def.kind == Kind::RuinedPortal) {
        if (def.portalSetups.empty()) return false;
        const PortalSetup* setup = &def.portalSetups[0];
        if (def.portalSetups.size() > 1) {
            float total = 0;
            for (const PortalSetup& p : def.portalSetups) total += p.weight;
            float pick = r.nextFloat();
            setup = nullptr;
            for (const PortalSetup& p : def.portalSetups) {
                pick -= p.weight / total;
                if (pick < 0.0f) {
                    setup = &p;
                    break;
                }
            }
            if (setup == nullptr) return false;
        }
        const bool airPocket = setup->airPocket == 0.0f ? false : setup->airPocket == 1.0f ? true : r.nextFloat() < setup->airPocket;
        std::string name;
        if (r.nextFloat() < 0.05f) name = "minecraft:ruined_portal/giant_portal_" + std::to_string(r.nextInt(3) + 1);
        else name = "minecraft:ruined_portal/portal_" + std::to_string(r.nextInt(10) + 1);
        const auto tmpl = s.templateNamed(name);
        const int rotation = r.nextInt(4);
        const int mirror = r.nextFloat() < 0.5f ? 0 : 2;
        const std::array<int, 3> pivot{tmpl->size[0] / 2, 0, tmpl->size[2] / 2};
        const BoundingBox b = templateBox(*tmpl, {chunkX * 16, 0, chunkZ * 16}, rotation, pivot, mirror);
        const auto center = b.center();
        const bool oceanFloor = setup->placement == 2;
        const int surface = context.baseHeight(center[0], center[2], oceanFloor) - 1;
        const int span = b.span()[1];
        const int minY = context.minY + 15;
        const auto between = [&r](int lo, int hi) { return r.nextInt(hi - lo + 1) + lo; };
        const auto within = [&](int lo, int hi) { return lo < hi ? between(lo, hi) : hi; };
        int newY = surface;
        switch (setup->placement) {
            case 5:
                if (airPocket) newY = between(32, 100);
                else if (r.nextFloat() < 0.5f) newY = between(27, 29);
                else newY = between(29, 100);
                break;
            case 3: newY = within(70, surface - span); break;
            case 4: newY = within(minY, surface - span); break;
            case 1: newY = surface - span + between(2, 8); break;
            default: break;
        }
        int y = newY;
        for (; y > minY; --y) {
            int solid = 0;
            for (const auto& [x, z] : {std::pair{b.minX, b.minZ}, std::pair{b.maxX, b.minZ}, std::pair{b.minX, b.maxZ}, std::pair{b.maxX, b.maxZ}}) {
                if (context.baseSolid(x, y, z, oceanFloor)) ++solid;
            }
            if (solid >= 3) break;
        }
        const std::array<int, 3> origin{chunkX * 16, y, chunkZ * 16};
        bool cold = false;
        if (setup->canBeCold) {
            const BiomeId biome = context.noiseBiome(origin[0] >> 2, origin[1] >> 2, origin[2] >> 2);
            const worldgen::BiomeInfo& info = s.biomes->info(biome);
            const worldgen::BiomeTemperatureNoise& noise = worldgen::BiomeTemperatureNoise::instance();
            const float t = info.temperatureModifier == worldgen::TemperatureModifier::Frozen ? noise.frozen(origin[0], origin[2], info.temperature) : info.temperature;
            cold = noise.lapse(t, origin[0], origin[1], origin[2], 63) < 0.15f;
        }
        auto piece = makeTemplatePiece(s, "minecraft:rupo", name, origin, rotation, mirror, pivot);
        piece->handler = TemplatePiece::Handler::RuinedPortal;
        piece->portal = *setup;
        piece->airPocket = airPocket;
        piece->cold = cold;
        piece->ignore = {"structure_block"};
        if (!airPocket) piece->ignore.push_back("air");
        auto list = std::make_shared<ProcessorList>();
        auto rules = std::make_shared<Processor>();
        rules->kind = Processor::Kind::Rule;
        const auto rule = [&](const char* from, float chance, const char* to) {
            ProcessorRule pr;
            pr.input.kind = chance < 1.0f ? RuleTestDef::Kind::RandomBlock : RuleTestDef::Kind::Block;
            pr.input.block = s.blockIndex(from);
            pr.input.probability = chance;
            pr.output = s.block(to);
            rules->rules.push_back(pr);
        };
        rule("gold_block", 0.3f, "air");
        if (oceanFloor) rule("lava", 1.0f, "magma_block");
        else if (cold) rule("lava", 1.0f, "netherrack");
        else rule("lava", 0.2f, "magma_block");
        if (!cold) rule("netherrack", 0.07f, "magma_block");
        list->push_back(rules);
        auto age = std::make_shared<Processor>();
        age->kind = Processor::Kind::BlockAge;
        age->integrity = setup->mossiness;
        list->push_back(age);
        auto prot = std::make_shared<Processor>();
        prot->kind = Processor::Kind::Protected;
        prot->set = s.blockSet("#minecraft:features_cannot_replace");
        list->push_back(prot);
        auto lava = std::make_shared<Processor>();
        lava->kind = Processor::Kind::LavaSubmerged;
        list->push_back(lava);
        if (setup->blackstone) {
            auto blackstone = std::make_shared<Processor>();
            blackstone->kind = Processor::Kind::BlackstoneReplace;
            list->push_back(blackstone);
        }
        piece->processorList = list;
        stub = origin;
        start.pieces.push_back(std::move(piece));
        return true;
    }
    if (def.kind == Kind::Igloo) {
        stub = {cx, context.baseHeight(cx, cz, false) - 1, cz};
        const int rotation = r.nextInt(4);
        const std::array<int, 3> origin{chunkX * 16, 90, chunkZ * 16};
        const auto add = [&](const char* name, std::array<int, 3> offset, std::array<int, 3> pivot, int depth, bool top) {
            auto p = makeTemplatePiece(s, "minecraft:iglu", name, {origin[0] + offset[0], origin[1] + offset[1] - depth, origin[2] + offset[2]}, rotation, 0, pivot);
            p->handler = TemplatePiece::Handler::Igloo;
            p->iglooOffset = offset;
            p->iglooTop = top;
            p->ignore = {"structure_block"};
            start.pieces.push_back(std::move(p));
        };
        if (r.nextDouble() < 0.5) {
            const int depth = r.nextInt(8) + 4;
            add("minecraft:igloo/bottom", {0, -3, -2}, {3, 6, 7}, depth * 3, false);
            for (int i = 0; i < depth - 1; ++i) add("minecraft:igloo/middle", {2, -3, 4}, {1, 3, 1}, i * 3, false);
        }
        add("minecraft:igloo/top", {0, 0, 0}, {3, 5, 5}, 0, true);
        return true;
    }
    return false;
}

}  // namespace sdetail

}  // namespace falcon
