#include "falcon/assets/snbt.hpp"
#include "falcon/game/game_session.hpp"

#include "falcon/render/block_entity_quads.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <climits>
#include <fstream>
#include <cmath>

// GameSession: signs (SignBlock, SignBlockEntity, SignItem, the SignApplicators) and banners (BannerBlockEntity) of a world played here: their
// block entity data lives in the block storages (StorageKind::Sign / Banner) and is drawn as part of the chunk (render/block_entity_quads).

namespace falcon {
std::string legacyText(const StyledText& styled);  // (game_commands.cpp)
namespace {

// An NBT text component (SNBT's {text:"Hi",color:"red",bold:1b}) as the JSON parseChatComponent reads.
nlohmann::json componentJson(const NbtTag& t) {
    switch (t.type) {
        case NbtTag::Type::Compound: {
            if (t.fields.size() == 1 && t.fields.begin()->first.empty()) return componentJson(t.fields.begin()->second);  // (a list of several kinds wraps each so)
            nlohmann::json o = nlohmann::json::object();
            for (const auto& [k, v] : t.fields) o[k] = componentJson(v);
            return o;
        }
        case NbtTag::Type::List: {
            nlohmann::json a = nlohmann::json::array();
            for (const NbtTag& v : t.items) a.push_back(componentJson(v));
            return a;
        }
        case NbtTag::Type::String: return t.text;
        case NbtTag::Type::Byte: return t.integer != 0;
        case NbtTag::Type::Float:
        case NbtTag::Type::Double: return t.real;
        default: return t.integer;
    }
}

// A sign's line: a text component (a compound, or a string holding the JSON of one) kept with section codes for its colours and bold;
// plain text as it is.
std::string signLine(const NbtTag& m) {
    if (m.type == NbtTag::Type::Compound || m.type == NbtTag::Type::List) return legacyText(parseChatComponent(componentJson(m)));
    const std::string& text = m.text;
    if (!text.empty() && (text[0] == '{' || text[0] == '[' || text[0] == '"')) {
        const StyledText styled = parseChatComponentJson(text);
        if (!styled.empty()) return legacyText(styled);
    }
    return text;
}

SignSideText readSide(const NbtTag* t) {
    SignSideText side;
    if (t == nullptr) return side;
    if (const NbtTag* m = t->get("messages"); m != nullptr) {
        for (std::size_t i = 0; i < m->items.size() && i < 4; ++i) side.lines[i] = signLine(m->items[i]);
    }
    side.color = t->getString("color", "black");
    side.glow = t->getInt("has_glowing_text") != 0;
    return side;
}

NbtTag writeSide(const SignSideText& side) {
    std::vector<NbtTag> lines;
    for (const std::string& line : side.lines) lines.push_back(NbtTag::ofString(line));
    NbtTag t = NbtTag::compound();
    t.put("messages", NbtTag::ofList(std::move(lines)));
    t.put("color", NbtTag::ofString(side.color));
    t.put("has_glowing_text", NbtTag::ofBool(side.glow));
    return t;
}

// A decorated pot's sherd (or brick) item id -> the picture of that side: "" for the plain side (DecoratedPotPatterns.getPatternFromItem).
std::string sherdPicture(std::string id) {
    if (id.starts_with("minecraft:")) id.erase(0, 10);
    if (!id.ends_with("_pottery_sherd")) return {};
    return "entity/decorated_pot/" + id.substr(0, id.size() - 14) + "_pottery_pattern";
}

}  // namespace

// The pot_decorations component (back, left, right, front item ids) in either text form; empty for none.
static std::vector<std::string> potDecorations(const std::string& components) {
    std::vector<std::string> out;
    for (const auto& [key, value] : componentEntries(components)) {
        if (key != "pot_decorations" && key != "minecraft:pot_decorations") continue;
        std::string item;
        for (const char c : value + ",") {
            if (c == ',') {
                if (!item.empty()) out.push_back(item.find(':') == std::string::npos ? "minecraft:" + item : item);
                item.clear();
            } else if (c != '[' && c != ']' && c != '"' && c != '\'' && c != ' ') {
                item += c;
            }
        }
    }
    if (out.size() > 4) out.resize(4);
    return out;
}

// SignItem / BannerItem put down: a sign opens its editor for the front (SignBlockEntity.openTextEdit); a banner keeps the item's patterns.
void GameSession::blockEntityPlaced(const std::array<int, 3>& at, Block placed, const ItemStack& from) {
    const std::string& name = registry_->type(placed).name;
    if (const StorageKind kind = storageKindOf(name); kind != StorageKind::None && kind != StorageKind::EnderChest) {  // (BlockItem: the item's custom_name and container go to the block entity)
        const auto contents = containerContents(from);
        if (!from.customName.empty() || !contents.empty()) {
            BlockStorage& s = storages_.ensure(at, kind);
            if (!from.customName.empty()) s.data.put("CustomName", NbtTag::ofString(from.customName));
            for (const auto& [slot, stack] : contents) {
                if (slot >= 0 && slot < s.items.size()) s.items.item(slot) = stack;
            }
        }
        return;
    }
    if (name.ends_with("copper_golem_statue")) {
        if (!from.customName.empty()) storages_.ensure(at, StorageKind::Statue).data.put("CustomName", NbtTag::ofString(from.customName));
        return;
    }
    if (isMasterBlock(placed)) {  // CommandBlock.setPlacedBy: a chain one is always active, and the output is kept when commands answer at all
        BlockStorage* s = masterData(at[0], at[1], at[2]);
        if (s->kind == StorageKind::Command) s->data.put("TrackOutput", NbtTag::ofBool(gameRuleOn("send_command_feedback"))).put("auto", NbtTag::ofBool(name == "chain_command_block"));
        return;
    }
    if (name == "player_head" || name == "player_wall_head") {  // SkullBlockEntity: whose head it is (the item's profile)
        const std::string profile = componentValue(from.components, "profile");
        auto parsed = profile.empty() ? std::nullopt : parseSnbt(profile);
        if (!parsed) return;
        BlockStorage& head = storages_.ensure(at, StorageKind::Skull);
        head.data.put("profile", std::move(*parsed));
        wantHeadSkin(head);
        renderer_.remeshBlock(at[0], at[1], at[2]);
    } else if (isSignBlock(name)) {
        storages_.ensure(at, StorageKind::Sign);
        signEdit_ = SignEditRequest{at, true, SignSideText{}, isHangingSign(name), signWood(name), name.find("_wall_") != std::string::npos};
    } else if (name == "beehive" || name == "bee_nest") {  // a silk-touched hive: its honey (block_state) and its bees (bees) come back
        const std::string state = componentValue(from.components, "block_state");
        if (const std::size_t at0 = state.find("honey_level"); at0 != std::string::npos) {
            const std::size_t digit = state.find_first_of("012345", at0);
            if (digit != std::string::npos) setBlock(at[0], at[1], at[2], registry_->with(placed, "honey_level", std::string(1, state[digit])));
        }
        const std::string bees = componentValue(from.components, "bees");
        int n = 0;
        for (std::size_t p = bees.find("entity_data"); p != std::string::npos; p = bees.find("entity_data", p + 1)) ++n;
        if (mobSim_ && n > 0) mobSim_->putBees(at[0], at[1], at[2], std::min(n, 3));
    } else if (name == "decorated_pot") {  // DecoratedPotBlockEntity: the item's pot_decorations
        const std::vector<std::string> sherds = potDecorations(from.components);
        if (sherds.empty()) return;
        std::vector<NbtTag> list;
        for (const std::string& s : sherds) list.push_back(NbtTag::ofString(s));
        storages_.ensure(at, StorageKind::Pot).data.put("sherds", NbtTag::ofList(std::move(list)));
        renderer_.remeshBlock(at[0], at[1], at[2]);
    } else if (name.ends_with("_banner")) {
        const auto patterns = bannerPatterns(from);
        if (!from.customName.empty()) storages_.ensure(at, StorageKind::Banner).data.put("CustomName", NbtTag::ofString(from.customName));  // (BannerBlockEntity.name: what a map marker shows)
        if (patterns.empty()) return;
        std::vector<NbtTag> list;
        for (const auto& [pattern, color] : patterns) {
            NbtTag p = NbtTag::compound();
            p.put("pattern", NbtTag::ofString("minecraft:" + pattern)).put("color", NbtTag::ofString(color));
            list.push_back(std::move(p));
        }
        storages_.ensure(at, StorageKind::Banner).data.put("patterns", NbtTag::ofList(std::move(list)));
        renderer_.remeshBlock(at[0], at[1], at[2]);
    }
}

// A sign or banner block that goes (or turns into another block) takes its data with it; a banner's patterns wait for its drop (collectDrop).
void GameSession::blockEntityReplaced(Block old, Block now, int x, int y, int z) {
    if (registry_->state(old).block == registry_->state(now).block) return;
    BlockStorage* s = storages_.find({x, y, z});
    if (s != nullptr && remote_) return storages_.take({x, y, z}), void();  // (the server sends what the new block holds)
    if (s == nullptr || (s->kind != StorageKind::Sign && s->kind != StorageKind::Banner && s->kind != StorageKind::Pot && s->kind < StorageKind::Skull)) return;
    if (s->kind == StorageKind::Statue) {  // (scraped, waxed or a stage older it is the same statue; its item keeps the name)
        if (registry_->type(now).name.ends_with("copper_golem_statue")) return;
        brokenStorage_ = {{x, y, z}, s->data.getString("CustomName"), {}};
    } else if (s->kind != StorageKind::Sign && s->kind <= StorageKind::Skull) brokenBanner_ = std::make_pair(std::array<int, 3>{x, y, z}, s->data);
    storages_.take({x, y, z});
}

// The banner_patterns component a banner broken at this place gives its item (the loot table's copy_components), "" for none.
std::string GameSession::brokenBannerPatterns(int x, int y, int z) {
    if (!brokenBanner_ || brokenBanner_->first != std::array<int, 3>{x, y, z}) return {};
    std::string out;
    if (const NbtTag* sherds = brokenBanner_->second.get("sherds"); sherds != nullptr) {  // (a pot's pot_decorations)
        for (const NbtTag& s : sherds->items) out += std::string(out.empty() ? "" : ",") + "\"" + s.text + "\"";
    }
    if (const NbtTag* list = brokenBanner_->second.get("patterns"); list != nullptr) {
        for (const NbtTag& p : list->items) out += std::string(out.empty() ? "" : ",") + "{pattern:\"" + p.getString("pattern") + "\",color:\"" + p.getString("color") + "\"}";
    }
    brokenBanner_.reset();
    return out.empty() ? out : "[" + out + "]";
}

// The right click on a sign (SignBlock.useItemOn / useWithoutItem): dye, glow ink, an ink sac or honeycomb in the hand changes the side the player faces
// (when it has text); else that side's editor opens, unless the sign is waxed.
bool GameSession::useSign(int x, int y, int z) {
    const Block block = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(block).name;
    if (!isSignBlock(name)) return false;
    BlockStorage& s = storages_.ensure({x, y, z}, StorageKind::Sign);
    // SignBlockEntity.isFacingFrontText: within 90 degrees of the way the front faces.
    const double dx = player_.x - (x + 0.5), dz = player_.z - (z + 0.5);
    const float playerAngle = static_cast<float>(std::atan2(dz, dx) * 180.0 / 3.14159265358979) - 90.0f;
    float diff = std::fmod(std::abs(signYRotation(*registry_, block) - playerAngle), 360.0f);
    if (diff > 180.0f) diff = 360.0f - diff;
    const bool front = diff <= 90.0f;
    const char* key = front ? "front_text" : "back_text";
    SignSideText side = readSide(s.data.get(key));
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    if (s.data.getInt("is_waxed") != 0) {
        playWorldSound("block.sign.waxed_interact_fail", SoundSource::Blocks, 1.0f, 1.0f, &where);
        swingArm();
        return true;
    }
    ItemStack& held = inventory_.selectedItem();
    const std::string item = held.isEmpty() ? std::string() : held.type().name;
    const bool hasText = !side.empty();
    bool applied = false;
    std::string sound;
    if (hasText && item.ends_with("_dye") && isDyeName(item.substr(0, item.size() - 4)) && side.color != item.substr(0, item.size() - 4)) {
        side.color = item.substr(0, item.size() - 4), applied = true, sound = "item.dye.use";
    } else if (hasText && item == "glow_ink_sac" && !side.glow) {
        side.glow = true, applied = true, sound = "item.glow_ink_sac.use";
    } else if (hasText && item == "ink_sac" && side.glow) {
        side.glow = false, applied = true, sound = "item.ink_sac.use";
    } else if (item == "honeycomb") {
        s.data.put("is_waxed", NbtTag::ofBool(true));
        playWorldSound("item.honeycomb.wax_on", SoundSource::Blocks, 1.0f, 1.0f, &where);
        if (!creative()) held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
        swingArm();
        return true;
    }
    if (applied) {
        s.data.put(key, writeSide(side));
        playWorldSound(sound, SoundSource::Blocks, 1.0f, 1.0f, &where);
        if (!creative()) held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
        renderer_.remeshBlock(x, y, z);
        swingArm();
        return true;
    }
    signEdit_ = SignEditRequest{{x, y, z}, front, side, isHangingSign(name), signWood(name), name.find("_wall_") != std::string::npos};
    return true;
}

void GameSession::editSign(int x, int y, int z, bool front) {
    const std::string& name = registry_->type(renderer_.level().block(x, y, z)).name;
    const BlockStorage* s = storages_.find({x, y, z});
    SignSideText side = readSide(s != nullptr ? s->data.get(front ? "front_text" : "back_text") : nullptr);
    for (std::string& line : side.lines) {  // (what is typed is plain text: SignEditScreen takes Component.getString)
        for (std::size_t at = line.find("\xC2\xA7"); at != std::string::npos; at = line.find("\xC2\xA7", at)) line.erase(at, 3);
    }
    signEdit_ = SignEditRequest{{x, y, z}, front, side, isHangingSign(name), signWood(name), name.find("_wall_") != std::string::npos};
}

// The editor's Done (ServerboundSignUpdatePacket): the lines go on the side that was edited, if the sign is still there.
void GameSession::setSignText(const std::array<int, 3>& pos, bool front, const std::array<std::string, 4>& lines) {
    if (remote_) remote_->sendSignUpdate(pos[0], pos[1], pos[2], front, lines);  // (always: the server keeps the sign for this player until then)
    if (!isSignBlock(registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name)) return;
    BlockStorage& s = storages_.ensure(pos, StorageKind::Sign);
    const char* key = front ? "front_text" : "back_text";
    SignSideText side = readSide(s.data.get(key));
    side.lines = lines;
    s.data.put(key, writeSide(side));
    renderer_.remeshBlock(pos[0], pos[1], pos[2]);
}

const std::vector<std::string>& GameSession::bannerPatternTag(const std::string& tag) {
    if (const auto it = bannerPatternTags_.find(tag); it != bannerPatternTags_.end()) return it->second;
    std::vector<std::string> out;
    bannerPatternTags_[tag];  // (a tag naming itself ends here)
    std::ifstream in(dataRoot_ / "data" / "minecraft" / "tags" / "banner_pattern" / (tag + ".json"));
    const nlohmann::json doc = nlohmann::json::parse(in, nullptr, false);
    if (doc.is_object() && doc.contains("values") && doc["values"].is_array()) {
        for (const nlohmann::json& v : doc["values"]) {
            std::string id = v.is_string() ? v.get<std::string>() : v.is_object() ? v.value("id", std::string()) : std::string();
            if (id.empty()) continue;
            const bool nested = id[0] == '#';
            if (nested) id.erase(0, 1);
            if (id.starts_with("minecraft:")) id.erase(0, 10);
            if (nested) {
                const std::vector<std::string> inner = bannerPatternTag(id);
                out.insert(out.end(), inner.begin(), inner.end());
            } else {
                out.push_back(id);
            }
        }
    }
    return bannerPatternTags_[tag] = std::move(out);
}

// A banner's pattern layers (BannerPatternLayers): each pattern's picture and its dye's colour.
static std::vector<std::pair<std::string, std::uint32_t>> bannerLayers(const BlockStorage& storage) {
    std::vector<std::pair<std::string, std::uint32_t>> layers;
    if (const NbtTag* list = storage.data.get("patterns"); list != nullptr) {
        for (const NbtTag& p : list->items) {
            std::string pattern = p.getString("pattern");
            if (pattern.starts_with("minecraft:")) pattern.erase(0, 10);
            layers.emplace_back(pattern, dyeDiffuseColor(p.getString("color")));
        }
    }
    return layers;
}

// BannerRenderer.submit: flag.xRot = (-0.0125 + 0.01 cos(2 pi t)) pi, t = (floorMod(7x + 9y + 13z + gameTime, 100) + partialTick) / 100, about
// the flag's pivot; drawn for the banners within 64 blocks (BlockEntityRenderer.getViewDistance), the pole still.
void GameSession::renderBanners(const std::array<double, 3>& cam) {
    if (!bannerSway_) return;
    std::vector<std::pair<Block, std::array<double, 3>>> blocks;
    std::vector<std::vector<ModelQuad>> quads;
    std::vector<std::vector<std::uint32_t>> colours;
    for (const auto& [pos, storage] : storages_.all()) {
        if (storage->kind != StorageKind::Banner) continue;
        const double dx = pos[0] + 0.5 - cam[0], dy = pos[1] + 0.5 - cam[1], dz = pos[2] + 0.5 - cam[2];
        if (dx * dx + dy * dy + dz * dz > 64.0 * 64.0) continue;
        const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
        std::array<double, 3> pivot{}, axis{};
        if (!models_.bannerFlagPivot(b, pivot, axis)) continue;
        const StateRender& base = models_.render(b);
        if (base.parts.size() < 2 || base.parts[0].variants.empty() || base.parts[1].variants.empty() || !base.parts[0].variants[0].quads || !base.parts[1].variants[0].quads) continue;
        const long long phase = ((pos[0] * 7LL + pos[1] * 9LL + pos[2] * 13LL + gameTime_) % 100 + 100) % 100;
        const double t = (static_cast<double>(phase) + partialTick_) / 100.0;
        const double angle = (-0.0125 + 0.01 * std::cos(2.0 * 3.14159265358979 * t)) * 3.14159265358979;
        const double c = std::cos(angle), s = std::sin(angle);
        const auto turn = [&](ModelQuad q) {  // (Rodrigues about the axis through the pivot)
            for (auto& p : q.pos) {
                const double v[3] = {p[0] - pivot[0], p[1] - pivot[1], p[2] - pivot[2]};
                const double kv = axis[0] * v[0] + axis[1] * v[1] + axis[2] * v[2];
                const double cr[3] = {axis[1] * v[2] - axis[2] * v[1], axis[2] * v[0] - axis[0] * v[2], axis[0] * v[1] - axis[1] * v[0]};
                for (int i = 0; i < 3; ++i) p[static_cast<std::size_t>(i)] = static_cast<float>(pivot[static_cast<std::size_t>(i)] + v[i] * c + cr[i] * s + axis[static_cast<std::size_t>(i)] * kv * (1.0 - c));
            }
            return q;
        };
        std::vector<ModelQuad> q;
        std::vector<std::uint32_t> rgb;
        for (const ModelQuad& m : *base.parts[0].variants[0].quads) q.push_back(m), rgb.push_back(0xFFFFFF);
        const std::uint32_t dye = models_.tintColor(base, pos[0], pos[1], pos[2]);
        for (const ModelQuad& m : *base.parts[1].variants[0].quads) q.push_back(turn(m)), rgb.push_back(dye);
        for (const ExtraQuad& e : models_.bannerPatternQuads(b, bannerLayers(*storage))) q.push_back(turn(e.quad)), rgb.push_back(e.rgb);
        blocks.push_back({b, {static_cast<double>(pos[0]), static_cast<double>(pos[1]), static_cast<double>(pos[2])}});
        quads.push_back(std::move(q));
        colours.push_back(std::move(rgb));
    }
    hand_.renderMovingBlocks(renderer_, renderer_.viewProjection(), blocks, cam, &quads, &colours);
}

// The quads of the signs and banners in a section, for the mesher (WorldRenderer::setBlockExtras).
void GameSession::blockExtras(int cx, int sy, int cz, std::vector<BlockExtra>& out) {
    auto& all = storages_.all();
    const int x0 = cx * 16, y0 = kMinY + sy * 16, z0 = cz * 16;
    for (auto it = all.lower_bound({x0, INT_MIN, INT_MIN}); it != all.end() && it->first[0] < x0 + 16; ++it) {
        const auto& [pos, storage] = *it;
        if (pos[1] < y0 || pos[1] >= y0 + 16 || pos[2] < z0 || pos[2] >= z0 + 16) continue;
        if (storage->kind != StorageKind::Sign && storage->kind != StorageKind::Banner && storage->kind != StorageKind::Pot && storage->kind != StorageKind::Skull) continue;
        const Block block = renderer_.level().block(pos[0], pos[1], pos[2]);
        std::vector<ExtraQuad> quads;
        if (storage->kind == StorageKind::Banner && bannerSway_ && registry_->type(block).name.ends_with("_banner")) {  // (drawn each frame: renderBanners)
            out.push_back({pos[0] - x0, pos[1] - y0, pos[2] - z0, nullptr, true});
            continue;
        }
        if (storage->kind == StorageKind::Skull) {  // (a player's head in the skin its profile names)
            BlockModels::BlockEntityPose pose;
            pose.skin = "skin/" + storage->data.getString("skin");
            if (!registry_->type(block).name.starts_with("player_") || !models_.hasPicture(pose.skin)) continue;
            for (const ModelQuad& q : models_.posedQuads(block, pose)) quads.push_back(ExtraQuad{q});
            if (!quads.empty()) out.push_back({pos[0] - x0, pos[1] - y0, pos[2] - z0, std::make_shared<const std::vector<ExtraQuad>>(std::move(quads)), true});
            continue;
        }
        if (storage->kind == StorageKind::Pot) {  // (the whole pot with its sherds stands in for the plain one)
            if (blockAnims_.count(pos) != 0) continue;
            BlockModels::BlockEntityPose pose;
            if (const NbtTag* list = storage->data.get("sherds"); list != nullptr) {
                for (std::size_t i = 0; i < list->items.size() && i < 4; ++i) pose.sherds[i] = sherdPicture(list->items[i].text);
            }
            for (const ModelQuad& q : models_.posedQuads(block, pose)) quads.push_back(ExtraQuad{q});
            if (!quads.empty()) out.push_back({pos[0] - x0, pos[1] - y0, pos[2] - z0, std::make_shared<const std::vector<ExtraQuad>>(std::move(quads)), true});
            continue;
        }
        if (storage->kind == StorageKind::Sign) {
            quads = signTextQuads(models_, services_.font, block, readSide(storage->data.get("front_text")), readSide(storage->data.get("back_text")));
        } else {
            quads = models_.bannerPatternQuads(block, bannerLayers(*storage));
        }
        if (!quads.empty()) out.push_back({pos[0] - x0, pos[1] - y0, pos[2] - z0, std::make_shared<const std::vector<ExtraQuad>>(std::move(quads))});
    }
    for (auto it = blockAnims_.lower_bound({x0, INT_MIN, INT_MIN}); it != blockAnims_.end() && it->first[0] < x0 + 16; ++it) {  // (drawn each frame while they move)
        const auto& pos = it->first;
        if (pos[1] >= y0 && pos[1] < y0 + 16 && pos[2] >= z0 && pos[2] < z0 + 16) out.push_back({pos[0] - x0, pos[1] - y0, pos[2] - z0, nullptr, true});
    }
}

}  // namespace falcon
