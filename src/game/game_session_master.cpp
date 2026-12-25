// The game master's blocks: command blocks (CommandBlock, BaseCommandBlock), structure blocks (StructureBlockEntity) and jigsaw blocks (JigsawBlockEntity).
// Their data is kept as the game keeps it, by its own names, in the block's BlockStorage. Horizon is a behaviour reference only (LGPL).
#include "command_runner.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/level_summary.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/world/world_save.hpp"

#include <algorithm>
#include <cmath>
#include <ctime>
#include <fstream>

namespace falcon {
namespace {

constexpr int kNobody = -1;  // (CommandRunner::Source::mob of what no entity runs)

NbtTag whole(long long v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); }
std::string withNamespace(const std::string& id) { return id.empty() || id.find(':') != std::string::npos ? id : "minecraft:" + id; }

std::array<int, 3> stepOf(std::string_view facing) {
    return facing == "down" ? std::array{0, -1, 0} : facing == "up" ? std::array{0, 1, 0} : facing == "south" ? std::array{0, 0, 1} : facing == "west" ? std::array{-1, 0, 0}
         : facing == "east" ? std::array{1, 0, 0} : std::array{0, 0, -1};
}
bool isCommandBlock(const std::string& name) { return name.ends_with("command_block"); }

}  // namespace

bool GameSession::isMasterBlock(Block b) const {
    const std::string& n = registry_->type(b).name;
    return isCommandBlock(n) || n == "structure_block" || n == "jigsaw";
}

// Player.canUseGameMasterBlocks: in creative mode, with commands allowed.
bool GameSession::canUseMasterBlocks() const { return creative() && info_.allowCommands; }

BlockStorage* GameSession::masterData(int x, int y, int z) {
    const std::string& n = registry_->type(renderer_.level().block(x, y, z)).name;
    const StorageKind kind = isCommandBlock(n) ? StorageKind::Command : n == "structure_block" ? StorageKind::Structure : n == "jigsaw" ? StorageKind::Jigsaw : StorageKind::None;
    if (kind == StorageKind::None) return nullptr;
    BlockStorage* had = storages_.find({x, y, z});
    BlockStorage& s = had != nullptr && had->kind == kind ? *had : storages_.ensure({x, y, z}, kind);
    if (s.data.type != NbtTag::Type::Compound) s.data = NbtTag::compound();
    if (kind == StorageKind::Structure && !s.data.contains("mode")) {  // (a new one, with what the game starts it with)
        std::string mode(registry_->get(renderer_.level().block(x, y, z), "mode"));
        for (char& c : mode) c = static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
        s.data.put("mode", NbtTag::ofString(mode)).put("author", NbtTag::ofString(services_.playerName)).put("posY", whole(1)).put("ignoreEntities", NbtTag::ofBool(true));
        s.data.put("showboundingbox", NbtTag::ofBool(true)).put("integrity", NbtTag::ofString("1.0"));
    }
    if (kind == StorageKind::Jigsaw && !s.data.contains("joint")) {
        const std::string_view way = registry_->get(renderer_.level().block(x, y, z), "orientation");
        for (const char* key : {"name", "target", "pool"}) {
            if (!s.data.contains(key)) s.data.put(key, NbtTag::ofString("minecraft:empty"));
        }
        if (!s.data.contains("final_state")) s.data.put("final_state", NbtTag::ofString("minecraft:air"));
        s.data.put("joint", NbtTag::ofString(way.starts_with("up") || way.starts_with("down") ? "rollable" : "aligned"));
    }
    return &s;
}

// The right click (CommandBlock, StructureBlock and JigsawBlock.useWithoutItem): its screen, for a game master.
bool GameSession::useMasterBlock(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (!isMasterBlock(b) || !canUseMasterBlocks()) return false;
    const BlockStorage* s = masterData(x, y, z);
    masterEdit_ = MasterBlockRequest{{x, y, z}, s->kind, s->data, registry_->type(b).name, registry_->get(b, "conditional") == "true"};
    swingArm();
    return true;
}

// ServerGamePacketListenerImpl.handleSetCommandBlock / handleSetStructureBlock / handleSetJigsawBlock: what the screen's Done sends.
void GameSession::setMasterBlock(const std::array<int, 3>& pos, const NbtTag& data, const std::string& block, bool conditional, const std::string& action) {
    const auto [x, y, z] = pos;
    const Block now = renderer_.level().block(x, y, z);
    BlockStorage* s = masterData(x, y, z);
    if (s == nullptr) return;
    const auto say = [&](const char* key, const std::vector<std::string>& values) { addChatMessage(fill(services_.language.get(key), values)); };
    if (s->kind == StorageKind::Command) {
        const bool wasAuto = s->data.getBool("auto");
        NbtTag kept = s->data;
        for (const auto& [key, value] : data.fields) kept.put(key, value);
        if (!data.getBool("TrackOutput")) std::erase_if(kept.fields, [](const auto& f) { return f.first == "LastOutput"; });
        if (const auto type = registry_->find(block); type && isCommandBlock(block)) {
            const Block next = registry_->with(registry_->with(*type, "facing", registry_->get(now, "facing")), "conditional", conditional ? "true" : "false");
            if (next != now) setBlock(x, y, z, next);
        }
        storages_.ensure(pos, StorageKind::Command).data = std::move(kept);
        const BlockStorage& c = storages_.ensure(pos, StorageKind::Command);
        if (!wasAuto && c.data.getBool("auto") && !c.data.getBool("powered") && block != "chain_command_block") {  // (CommandBlockEntity.setAutomatic)
            (void)commandConditionMet(x, y, z);
            redstone_->later(x, y, z, 1);
        }
        if (const std::string command = c.data.getString("Command"); !command.empty())
            say(gameRuleOn("command_blocks_work") ? "advMode.setCommand.success" : "advMode.setCommand.disabled", {command});
        return;
    }
    for (const auto& [key, value] : data.fields) s->data.put(key, value);
    if (s->kind == StorageKind::Jigsaw) {
        if (!action.starts_with("generate")) return;
        // JigsawBlockEntity.generate: "generate <levels> <keep>", from the cell in front of it
        const std::string_view way = registry_->get(now, "orientation");
        const std::array<int, 3> d = stepOf(way.substr(0, way.find('_')));
        const std::size_t space = action.rfind(' ');
        const std::string levels = action.substr(9, space - 9);
        CommandRunner runner{*this, {"jigsaw"}, {}, "place"};
        runner.args = {{"pool", s->data.getString("pool")}, {"target", s->data.getString("target")}, {"max_depth", levels},
                       {"position", std::to_string(x + d[0]) + " " + std::to_string(y + d[1]) + " " + std::to_string(z + d[2])}};
        runner.src = {kNobody, x + 0.5, static_cast<double>(y), z + 0.5};
        CommandRunner::Frame quiet;
        runner.frame = &quiet;
        runner.keepJigsaws = action.substr(space + 1) == "1";
        runner.placeMade();
        return;
    }
    setStructureMode(pos, s->data.getString("mode"));
    s = masterData(x, y, z);
    const std::string name = structureNameOf(s->data);
    if (name.empty()) return say("structure_block.invalid_structure_name", {s->data.getString("name")});
    if (action == "save") say(s->data.getString("mode") == "SAVE" && saveStructure(pos, true) ? "structure_block.save_success" : "structure_block.save_failure", {name});
    else if (action == "load") {
        const auto size = structures() != nullptr && s->data.getString("mode") == "LOAD" ? structures()->templateSize(name) : std::nullopt;
        if (!size) return say("structure_block.load_not_found", {name});
        const bool same = s->data.getInt("sizeX") == (*size)[0] && s->data.getInt("sizeY") == (*size)[1] && s->data.getInt("sizeZ") == (*size)[2];
        s->data.put("sizeX", whole((*size)[0])).put("sizeY", whole((*size)[1])).put("sizeZ", whole((*size)[2]));
        if (same) loadStructure(pos);  // (the first press shows where it goes, the second one puts it there)
        say(same ? "structure_block.load_success" : "structure_block.load_prepare", {name});
    } else if (action == "detect") {
        const bool found = detectStructure(pos);
        say(found ? "structure_block.size_success" : "structure_block.size_failure", {name});
    }
}

// ---- command blocks ----

// CommandBlockEntity.markConditionMet: a conditional one runs only when the command block behind it succeeded.
bool GameSession::commandConditionMet(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    bool met = true;
    if (registry_->get(b, "conditional") == "true") {
        const std::array<int, 3> d = stepOf(registry_->get(b, "facing"));
        const BlockStorage* behind = storages_.find({x - d[0], y - d[1], z - d[2]});
        met = behind != nullptr && behind->kind == StorageKind::Command && behind->data.getInt("SuccessCount") > 0;
    }
    masterData(x, y, z)->data.put("conditionMet", NbtTag::ofBool(met));
    return met;
}

// CommandBlock and StructureBlock.neighborChanged: the redstone at the block, whenever something beside it changes.
void GameSession::masterPower(int x, int y, int z, bool power) {
    BlockStorage* s = masterData(x, y, z);
    if (s == nullptr || s->data.getBool("powered") == power) return;
    s->data.put("powered", NbtTag::ofBool(power));
    if (!power) return;
    if (s->kind == StorageKind::Command) {
        if (s->data.getBool("auto") || isBlockNamed(renderer_.level().block(x, y, z), "chain_command_block")) return;
        (void)commandConditionMet(x, y, z);
        redstone_->later(x, y, z, 1);
    } else if (s->kind == StorageKind::Structure) {  // StructureBlock.trigger
        const std::string mode = s->data.getString("mode");
        if (mode == "SAVE") (void)saveStructure({x, y, z}, false);
        else if (mode == "LOAD") loadStructure({x, y, z});
        else if (const std::string name = structureNameOf(s->data); mode == "CORNER" && structures() != nullptr && !name.empty()) structures()->forgetTemplate(name);
    }
}

// CommandBlock.tick
void GameSession::tickCommandBlock(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    BlockStorage* s = masterData(x, y, z);
    if (s == nullptr || s->kind != StorageKind::Command) return;
    const bool repeating = isBlockNamed(b, "repeating_command_block"), met = s->data.getBool("conditionMet");
    if (repeating) (void)commandConditionMet(x, y, z);
    if (!isBlockNamed(b, "chain_command_block")) {
        if (met) runCommandBlocks(x, y, z);
        else if (registry_->get(b, "conditional") == "true") s->data.put("SuccessCount", whole(0));
    }
    s = storages_.find({x, y, z});  // (its own command may have taken it away)
    if (s == nullptr || s->kind != StorageKind::Command) return;
    if (repeating && (s->data.getBool("powered") || s->data.getBool("auto"))) redstone_->later(x, y, z, 1);
    redstone_->blockChanged(x, y, z);
}

// CommandBlock.execute and executeChain: this one's command, then those of the chain it points into.
void GameSession::runCommandBlocks(int x, int y, int z) {
    if (masterData(x, y, z)->data.getString("Command").empty()) masterData(x, y, z)->data.put("SuccessCount", whole(0));
    else (void)performCommandBlock(x, y, z);
    std::array<int, 3> p{x, y, z};
    std::array<int, 3> d = stepOf(registry_->get(renderer_.level().block(x, y, z), "facing"));
    for (int left = std::atoi(gameRuleValue("max_command_sequence_length").c_str()); left > 0; --left) {
        for (std::size_t i = 0; i < 3; ++i) p[i] += d[i];
        const Block b = renderer_.level().block(p[0], p[1], p[2]);
        if (!isBlockNamed(b, "chain_command_block")) return;
        BlockStorage* s = masterData(p[0], p[1], p[2]);
        if (s->data.getBool("powered") || s->data.getBool("auto")) {
            if (commandConditionMet(p[0], p[1], p[2])) {
                if (!performCommandBlock(p[0], p[1], p[2])) return;
                redstone_->blockChanged(p[0], p[1], p[2]);
            } else {
                s->data.put("SuccessCount", whole(0));
            }
        }
        d = stepOf(registry_->get(b, "facing"));
    }
}

// BaseCommandBlock.performCommand; false when it already ran in this tick. ponytail: SuccessCount is 1 or 0, where the game counts each success of an /execute.
bool GameSession::performCommandBlock(int x, int y, int z) {
    BlockStorage* s = masterData(x, y, z);
    if (s->data.getInt("LastExecution", -1) == gameTime_) return false;
    std::string command = s->data.getString("Command");
    s->data.put("SuccessCount", whole(0)).put("LastExecution", NbtTag::ofInteger(NbtTag::Type::Long, gameTime_));
    if (command == "Searge") {
        s->data.put("LastOutput", NbtTag::ofString("#itzlipofutzli")).put("SuccessCount", whole(1));
        return true;
    }
    if (!gameRuleOn("command_blocks_work") || command.empty()) return true;
    if (command[0] == '/') command.erase(0, 1);
    const std::string_view facing = registry_->get(renderer_.level().block(x, y, z), "facing");
    CommandRunner::Source from;
    from.mob = kNobody, from.x = x + 0.5, from.y = y + 0.5, from.z = z + 0.5;
    from.yaw = facing == "south" ? 0.0f : facing == "west" ? 90.0f : facing == "north" ? 180.0f : 270.0f;
    std::string said;
    CommandRunner::Frame frame;
    frame.said = &said;
    bool ok = false;
    CommandRunner::perform(*this, command, &from, nullptr, &ok, &frame);
    s = storages_.find({x, y, z});  // (the command may have taken the block away, or changed what is kept)
    if (s == nullptr || s->kind != StorageKind::Command) return true;
    s->data.put("SuccessCount", whole(ok ? 1 : 0));
    if (s->data.getBool("TrackOutput", true) && !said.empty()) {
        char stamp[16] = "";
        const std::time_t now = std::time(nullptr);
        if (const std::tm* t = std::localtime(&now); t != nullptr) std::strftime(stamp, sizeof stamp, "[%H:%M:%S] ", t);
        s->data.put("LastOutput", NbtTag::ofString(stamp + said));
    }
    const std::string plain = "\xC2\xA7r", grey = "\xC2\xA7" "7\xC2\xA7" "o";
    if (ok) for (std::size_t p = said.find(plain); p != std::string::npos; p = said.find(plain, p + plain.size() + grey.size())) said.insert(p + plain.size(), grey);  // (it stays grey to its end)
    if (ok && !said.empty() && gameRuleOn("command_block_output") && gameRuleOn("send_command_feedback"))
        addChatMessage("\xC2\xA7" "7\xC2\xA7" "o" + fill(services_.language.get("chat.type.admin"), {"@", said}));
    return true;
}

// ---- structure blocks ----

const StructureSystem* GameSession::structures() const {
    const WorldPipeline* pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline.get();
    if (pipeline == nullptr) return nullptr;
    pipeline->structures().useWorldTemplates(savePath_.parent_path() / "generated");
    return &pipeline->structures();
}

// The structure block's name as an id; empty when it is no name (Identifier.tryParse) or would leave the folder.
std::string GameSession::structureNameOf(const NbtTag& data) const {
    const std::string name = withNamespace(data.getString("name"));
    const bool good = std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.' || c == '/' || c == ':'; });
    const std::string path = "/" + name.substr(std::min(name.size(), name.find(':') + 1)) + "/";
    const bool stays = path.find("/../") == std::string::npos && path.find("/./") == std::string::npos && path.find("//") == std::string::npos && !name.starts_with(".") && !name.starts_with(":");
    return good && stays && std::count(name.begin(), name.end(), ':') == 1 ? name : std::string();
}

void GameSession::setStructureMode(const std::array<int, 3>& pos, const std::string& mode) {
    std::string lower = mode;
    for (char& c : lower) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    const Block b = renderer_.level().block(pos[0], pos[1], pos[2]);
    if (const Block next = registry_->with(b, "mode", lower); next != b) setBlock(pos[0], pos[1], pos[2], next);
}

// StructureBlockEntity.saveStructure and StructureTemplate.fillFromWorld. `toFile`: in the world's `generated` folder; else until the game is left.
// ponytail: always a file, also for redstone's save, which the game keeps in memory only.
bool GameSession::saveStructure(const std::array<int, 3>& pos, bool /*toFile*/) {
    const BlockStorage* s = masterData(pos[0], pos[1], pos[2]);
    const std::string name = structureNameOf(s->data);
    if (name.empty() || structures() == nullptr) return false;
    const std::array<int, 3> from = {pos[0] + static_cast<int>(s->data.getInt("posX")), pos[1] + static_cast<int>(s->data.getInt("posY")), pos[2] + static_cast<int>(s->data.getInt("posZ"))};
    const std::array<int, 3> size = {static_cast<int>(s->data.getInt("sizeX")), static_cast<int>(s->data.getInt("sizeY")), static_cast<int>(s->data.getInt("sizeZ"))};
    if (std::any_of(size.begin(), size.end(), [](int v) { return v < 1 || v > 48; })) return false;
    const auto three = [](const std::array<int, 3>& v) { return NbtTag::ofList({whole(v[0]), whole(v[1]), whole(v[2])}); };
    CommandRunner reader{*this, {}, {}, {}};
    std::vector<NbtTag> palette, blocks, entities;
    std::map<int, int> known;  // state -> its place in the palette
    for (int y = 0; y < size[1]; ++y) {
        for (int z = 0; z < size[2]; ++z) {
            for (int x = 0; x < size[0]; ++x) {
                const std::array<int, 3> at = {from[0] + x, from[1] + y, from[2] + z};
                const Block b = renderer_.level().block(at[0], at[1], at[2]);
                if (isBlockNamed(b, "structure_void")) continue;
                const auto [it, fresh] = known.emplace(stateId(b), static_cast<int>(palette.size()));
                if (fresh) {
                    const std::string text = registry_->describe(b);
                    const std::size_t open = text.find('[');
                    NbtTag state = NbtTag::compound();
                    state.put("id", NbtTag::ofString("minecraft:" + registry_->type(b).name));
                    if (open != std::string::npos) {
                        NbtTag properties = NbtTag::compound();
                        for (std::size_t i = open + 1; i < text.size();) {
                            const std::size_t end = std::min(text.find_first_of(",]", i), text.size()), equals = text.find('=', i);
                            if (equals < end) properties.put(text.substr(i, equals - i), NbtTag::ofString(text.substr(equals + 1, end - equals - 1)));
                            i = end + 1;
                        }
                        if (!properties.fields.empty()) state.put("properties", std::move(properties));
                    }
                    palette.push_back(std::move(state));
                }
                NbtTag block = NbtTag::compound();
                block.put("pos", three({x, y, z})).put("state", whole(it->second));
                if (storages_.find(at) != nullptr) {
                    NbtTag data = reader.readData({'b', 0, at, {}, {}});
                    std::erase_if(data.fields, [](const auto& f) { return f.first == "x" || f.first == "y" || f.first == "z"; });
                    block.put("nbt", std::move(data));
                }
                blocks.push_back(std::move(block));
            }
        }
    }
    if (!s->data.getBool("ignoreEntities") && mobSim_) {  // (each mob whole, as Firecrest keeps it: another program finds only its id)
        const Aabb box{static_cast<double>(from[0]), static_cast<double>(from[1]), static_cast<double>(from[2]), static_cast<double>(from[0] + size[0]), static_cast<double>(from[1] + size[1]),
                       static_cast<double>(from[2] + size[2])};
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || m.x < box.minX || m.x >= box.maxX || m.y < box.minY || m.y >= box.maxY || m.z < box.minZ || m.z >= box.maxZ) continue;
            const double x = m.x - box.minX, y = m.y - box.minY, z = m.z - box.minZ;
            NbtTag at = NbtTag::ofList({}), e = NbtTag::compound(), nbt = NbtTag::compound();
            for (const double v : {x, y, z}) {
                NbtTag& d = at.items.emplace_back();
                d.type = NbtTag::Type::Double, d.real = v;
            }
            nbt.put("id", NbtTag::ofString("minecraft:" + std::string(m.species->id))).put("falcon", mobSim_->copyOf(m));
            e.put("pos", std::move(at)).put("blockPos", three({static_cast<int>(x), static_cast<int>(y), static_cast<int>(z)})).put("nbt", std::move(nbt));
            entities.push_back(std::move(e));
        }
    }
    NbtTag root = NbtTag::compound();
    root.put("size", three(size)).put("entities", NbtTag::ofList(std::move(entities))).put("blocks", NbtTag::ofList(std::move(blocks))).put("palette", NbtTag::ofList(std::move(palette)));
    root.put("DataVersion", whole(kCurrentDataVersion));
    const std::size_t colon = name.find(':');
    const std::filesystem::path file = savePath_.parent_path() / "generated" / name.substr(0, colon) / "structures" / (name.substr(colon + 1) + ".nbt");
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    writeNbtGzip(out, root);
    out.close();
    structures()->forgetTemplate(name);
    return !out.fail();
}

// StructureBlockEntity.placeStructure
void GameSession::loadStructure(const std::array<int, 3>& pos) {
    const NbtTag data = masterData(pos[0], pos[1], pos[2])->data;
    const std::string name = structureNameOf(data), rotation = data.getString("rotation"), mirror = data.getString("mirror");
    if (name.empty() || structures() == nullptr || !structures()->templateSize(name)) return;
    CommandRunner runner{*this, {"template"}, {}, "place"};
    runner.args = {{"template", name},
                   {"pos", std::to_string(pos[0] + data.getInt("posX")) + " " + std::to_string(pos[1] + data.getInt("posY")) + " " + std::to_string(pos[2] + data.getInt("posZ"))},
                   {"rotation", rotation == "CLOCKWISE_90" ? "clockwise_90" : rotation == "CLOCKWISE_180" ? "180" : rotation == "COUNTERCLOCKWISE_90" ? "counterclockwise_90" : "none"},
                   {"mirror", mirror == "LEFT_RIGHT" ? "left_right" : mirror == "FRONT_BACK" ? "front_back" : "none"},
                   {"integrity", data.getString("integrity", "1.0")}};
    runner.src = {kNobody, pos[0] + 0.5, static_cast<double>(pos[1]), pos[2] + 0.5};
    CommandRunner::Frame quiet;
    runner.frame = &quiet;
    runner.withEntities = !data.getBool("ignoreEntities");
    runner.placeMade();
}

// What a template holds besides its blocks, put where its blocks went: chests' items, signs' texts, and its mobs.
void GameSession::fillTemplate(const std::string& name, const std::array<int, 3>& at, int rotation, int mirror, bool entities) {
    const StructureSystem* system = structures();
    if (system == nullptr) return;
    CommandRunner writer{*this, {}, {}, {}};
    system->templateData(name, at, rotation, mirror, [&](const std::array<int, 3>& p, const NbtTag& data) {
        if (blockEntityKindOf(registry_->type(renderer_.level().block(p[0], p[1], p[2])).name) == StorageKind::None) return;
        (void)writer.writeData({'b', 0, p, {}, {}}, data);
    }, [&](const std::array<double, 3>& p, const NbtTag& nbt) {
        if (!entities || !mobSim_) return;
        if (const NbtTag* mob = nbt.get("falcon")) {
            (void)mobSim_->bring(*mob, p[0], p[1], p[2]);
            return;
        }
        CommandRunner::Frame quiet;
        const CommandRunner::Source from{kNobody, p[0], p[1], p[2]};
        CommandRunner::perform(*this, "summon " + nbt.getString("id") + " ~ ~ ~", &from, nullptr, nullptr, &quiet);
    });
}

// StructureBlockEntity.detectSize: the corner blocks of its name within 80 blocks span the structure.
bool GameSession::detectStructure(const std::array<int, 3>& pos) {
    BlockStorage* s = masterData(pos[0], pos[1], pos[2]);
    if (s->data.getString("mode") != "SAVE") return false;
    std::vector<std::array<int, 3>> corners;
    for (const auto& [at, other] : storages_.all()) {
        if (other->kind != StorageKind::Structure || other->data.getString("mode") != "CORNER" || other->data.getString("name") != s->data.getString("name")) continue;
        if (std::abs(at[0] - pos[0]) <= 80 && std::abs(at[2] - pos[2]) <= 80) corners.push_back({at[0], at[1], at[2]});
    }
    if (corners.empty()) return false;
    if (corners.size() == 1) corners.push_back(pos);
    std::array<int, 3> low = corners[0], high = corners[0];
    for (const auto& c : corners) {
        for (std::size_t i = 0; i < 3; ++i) low[i] = std::min(low[i], c[i]), high[i] = std::max(high[i], c[i]);
    }
    if (high[0] - low[0] <= 1 || high[1] - low[1] <= 1 || high[2] - low[2] <= 1) return false;
    s->data.put("posX", whole(low[0] - pos[0] + 1)).put("posY", whole(low[1] - pos[1] + 1)).put("posZ", whole(low[2] - pos[2] + 1));
    s->data.put("sizeX", whole(high[0] - low[0] - 1)).put("sizeY", whole(high[1] - low[1] - 1)).put("sizeZ", whole(high[2] - low[2] - 1));
    return true;
}

// The box a structure block shows of what it saves or will load (BlockEntityWithBoundingBoxRenderer), for a game master or a spectator within 96 blocks.
// ponytail: the invisible blocks in it (show_air) are not marked.
std::vector<std::array<double, 6>> GameSession::structureBoxes() {
    std::vector<std::array<double, 6>> out;
    if (remote_ || (!canUseMasterBlocks() && info_.gameType != 3)) return out;
    for (const auto& [at, s] : storages_.all()) {
        if (s->kind != StorageKind::Structure) continue;
        const std::string mode = s->data.getString("mode");
        if ((mode != "SAVE" && mode != "LOAD") || (mode == "LOAD" && !s->data.getBool("showboundingbox")) || std::hypot(at[0] + 0.5 - player_.x, at[1] + 0.5 - player_.y, at[2] + 0.5 - player_.z) > 96.0) continue;
        const std::array<double, 3> size = {static_cast<double>(s->data.getInt("sizeX")), static_cast<double>(s->data.getInt("sizeY")), static_cast<double>(s->data.getInt("sizeZ"))};
        if (size[0] < 1 || size[1] < 1 || size[2] < 1) continue;
        double sx = s->data.getString("mirror") == "FRONT_BACK" ? -size[0] : size[0], sz = s->data.getString("mirror") == "LEFT_RIGHT" ? -size[2] : size[2];
        const double ox = at[0] + static_cast<double>(s->data.getInt("posX")), oy = at[1] + static_cast<double>(s->data.getInt("posY")), oz = at[2] + static_cast<double>(s->data.getInt("posZ"));
        double x0 = sx < 0 ? ox + 1 : ox, z0 = sz < 0 ? oz + 1 : oz, x1 = x0 + sx, z1 = z0 + sz;
        const std::string rotation = s->data.getString("rotation");
        const auto turn = [&](double& x, double& z) {  // (about the corner block's middle)
            const double dx = x - ox - 0.5, dz = z - oz - 0.5;
            if (rotation == "CLOCKWISE_90") x = ox + 0.5 - dz, z = oz + 0.5 + dx;
            else if (rotation == "CLOCKWISE_180") x = ox + 0.5 - dx, z = oz + 0.5 - dz;
            else if (rotation == "COUNTERCLOCKWISE_90") x = ox + 0.5 + dz, z = oz + 0.5 - dx;
        };
        turn(x0, z0), turn(x1, z1);
        out.push_back({std::min(x0, x1), oy, std::min(z0, z1), std::max(x0, x1), oy + size[1], std::max(z0, z1)});
    }
    return out;
}

}  // namespace falcon
