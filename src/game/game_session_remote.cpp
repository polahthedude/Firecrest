// GameSession: playing on a server. The packets are taken in once a frame and become blocks, chunks, a player that is moved, a chat line; what the player does each tick
// is said back (the position, the keys, the sprint). The other players are drawn with their name over them, and Tab shows the player list.
#include "game_session_internal.hpp"
#include "falcon/game/dialog_screen.hpp"

#include "falcon/assets/resource_source.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/net/remote_looks.hpp"
#include "falcon/render/keyframe_animation.hpp"
#include "falcon/render/mob_pose.hpp"
#include "falcon/render/mob_renderer.hpp"
#include "falcon/render/player_body.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/util/log.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>

namespace falcon {

namespace {

// A dimension's number by its name (the overworld 0, the Nether 1, the End 2); -1 for a data pack's.
int dimensionIndexOf(const std::string& name) { return name == "minecraft:overworld" ? 0 : name == "minecraft:the_nether" ? 1 : name == "minecraft:the_end" ? 2 : -1; }

// A line of coloured runs as text with colour codes (the chat takes it in that form): each colour becomes the nearest of the sixteen.
std::string toLegacy(const StyledText& text) {
    static constexpr std::uint32_t kColors[16] = {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xFFAA00, 0xAAAAAA,
                                                  0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF};
    std::string out;
    for (const TextSpan& span : text) {
        out += "\xC2\xA7r";
        if (span.hasColor) {
            int best = 15;
            long long bestDistance = 1LL << 60;
            for (int i = 0; i < 16; ++i) {
                const long long dr = static_cast<long long>((span.rgb >> 16) & 255) - ((kColors[i] >> 16) & 255), dg = static_cast<long long>((span.rgb >> 8) & 255) - ((kColors[i] >> 8) & 255),
                                db = static_cast<long long>(span.rgb & 255) - (kColors[i] & 255);
                const long long d = dr * dr + dg * dg + db * db;
                if (d < bestDistance) {
                    bestDistance = d;
                    best = i;
                }
            }
            out += std::string("\xC2\xA7") + "0123456789abcdef"[best];
        }
        if (span.bold) out += "\xC2\xA7l";
        if (span.italic) out += "\xC2\xA7o";
        if (span.underlined) out += "\xC2\xA7n";
        if (span.strikethrough) out += "\xC2\xA7m";
        out += span.text;
    }
    return out;
}

}  // namespace

// (also the boss bars' names: game_session_dragon.cpp)
int styledWidth(const GuiGraphics& g, const StyledText& text) {
    int w = 0;
    for (const TextSpan& span : text) w += g.textWidth(span.text, span.bold);
    return w;
}

void drawStyled(GuiGraphics& g, const StyledText& text, float x, float y, std::uint32_t defaultRgb, bool shadow, std::uint32_t alpha = 0xFF000000u) {
    for (const TextSpan& span : text) {
        g.text(span.text, x, y, alpha | (span.hasColor ? span.rgb : defaultRgb), shadow, span.underlined, span.bold);
        x += static_cast<float>(g.textWidth(span.text, span.bold));
    }
}

namespace {

// What is thrown and drawn as the item it is (the entity type, the item): an ender pearl, a snowball ...
constexpr const char* kThrownTypes[] = {"ender_pearl", "snowball", "egg", "experience_bottle", "eye_of_ender", "small_fireball", "fireball", "wind_charge", "ice_ball"};
constexpr const char* kThrownItems[] = {"ender_pearl", "snowball", "egg", "experience_bottle", "ender_eye", "fire_charge", "fire_charge", "wind_charge", "ice_ball"};

// The number of an entity type in the entity type registry (`doc`: registries.json of the game's data, here and below).
int entityTypeNumber(const nlohmann::json& doc, const char* name) {
    if (!doc.is_object()) return -1;
    const auto registry = doc.find("minecraft:entity_type");
    if (registry == doc.end()) return -1;
    const auto entries = registry->find("entries");
    if (entries == registry->end()) return -1;
    const auto entry = entries->find(name);
    if (entry == entries->end()) return -1;
    return entry->value("protocol_id", -1);
}

// The entity types that can be drawn as mobs, by their number in the registry (registries.json), with their names.
std::map<int, std::string> mobTypeNumbers(const nlohmann::json& doc) {
    std::map<int, std::string> types;
    if (!doc.is_object()) return types;
    const auto registry = doc.find("minecraft:entity_type");
    if (registry == doc.end()) return types;
    const auto entries = registry->find("entries");
    if (entries == registry->end()) return types;
    std::vector<std::string> names = MobRenderer::supportedTypes();
    names.push_back("painting");
    names.push_back("item_frame");
    names.push_back("glow_item_frame");
    names.push_back("interaction");  // (nothing to see: a box a server puts there to be clicked)
    names.push_back("ominous_item_spawner");  // (drawn by renderShownItems)
    for (const char* thrown : kThrownTypes) names.emplace_back(thrown);
    for (const std::string& name : names) {
        const auto e = entries->find("minecraft:" + name);
        if (e != entries->end()) types[e->value("protocol_id", -1)] = name;
    }
    return types;
}

// The gravity and the drag per tick of what flies (Projectile: arrows are slowed by 1% and fall by 0.05, thrown things fall by 0.03, a thrown bottle by 0.07), by entity type number.
std::map<int, std::pair<float, float>> projectileTypeNumbers(const nlohmann::json& doc) {
    std::map<int, std::pair<float, float>> out;
    const struct { const char* name; float gravity; } kFlying[] = {{"arrow", 0.05f}, {"spectral_arrow", 0.05f}, {"ender_pearl", 0.03f}, {"snowball", 0.03f}, {"ice_ball", 0.03f}, {"egg", 0.03f}, {"experience_bottle", 0.07f}};
    for (const auto& f : kFlying) {
        const int id = entityTypeNumber(doc, (std::string("minecraft:") + f.name).c_str());
        if (id >= 0) out[id] = {f.gravity, 0.99f};
    }
    return out;
}

// The names of a registry by their numbers, without the namespace: a menu type is "generic_9x3".
std::vector<std::string> registryNames(const nlohmann::json& doc, const char* registry) {
    std::vector<std::string> names;
    if (!doc.is_object() || !doc.contains(registry) || !doc[registry].contains("entries")) return names;
    const nlohmann::json& entries = doc[registry]["entries"];
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        const int id = it.value().value("protocol_id", -1);
        if (id < 0 || id > 100000) continue;
        if (names.size() <= static_cast<std::size_t>(id)) names.resize(static_cast<std::size_t>(id) + 1);
        std::string name = it.key();
        if (name.compare(0, 10, "minecraft:") == 0) name.erase(0, 10);
        names[static_cast<std::size_t>(id)] = std::move(name);
    }
    return names;
}

// What each particle type of the game's registry carries after its number (needed to step over the particles in entity data).
std::unordered_map<int, net::ParticleData> particleKinds(const nlohmann::json& doc) {
    std::unordered_map<int, net::ParticleData> kinds;
    if (!doc.is_object()) return kinds;
    const auto registry = doc.find("minecraft:particle_type");
    if (registry == doc.end()) return kinds;
    const auto entries = registry->find("entries");
    if (entries == registry->end()) return kinds;
    for (const auto& [name, entry] : entries->items()) {
        const int number = entry.value("protocol_id", -1);
        const net::ParticleData kind = net::particleDataOf(name);
        if (number >= 0 && kind != net::ParticleData::None) kinds[number] = kind;
    }
    return kinds;
}

// The numbers of the item components that can be read (the game's data component type registry).
net::ComponentIds componentIds(const nlohmann::json& doc) {
    net::ComponentIds ids;
    if (!doc.is_object()) return ids;
    const auto registry = doc.find("minecraft:data_component_type");
    if (registry == doc.end()) return ids;
    const auto entries = registry->find("entries");
    if (entries == registry->end()) return ids;
    const auto id = [&](const char* name) {
        const auto e = entries->find(name);
        return e == entries->end() ? -1 : e->value("protocol_id", -1);
    };
    ids.damage = id("minecraft:damage");
    ids.repairCost = id("minecraft:repair_cost");
    ids.maxStackSize = id("minecraft:max_stack_size");
    ids.maxDamage = id("minecraft:max_damage");
    ids.unbreakable = id("minecraft:unbreakable");
    ids.customName = id("minecraft:custom_name");
    ids.itemName = id("minecraft:item_name");
    ids.enchantments = id("minecraft:enchantments");
    ids.glintOverride = id("minecraft:enchantment_glint_override");
    ids.tooltipDisplay = id("minecraft:tooltip_display");
    ids.customData = id("minecraft:custom_data");
    ids.mapId = id("minecraft:map_id");
    ids.baseColor = id("minecraft:base_color");
    for (const auto& [name, entry] : entries->items()) {  // every type the game has, with how it is written when that is known
        const int number = entry.value("protocol_id", -1);
        const net::ComponentKind kind = net::componentKindOf(name);
        if (number >= 0 && kind != net::ComponentKind::Unknown) ids.kinds[number] = kind;
    }
    return ids;
}

}  // namespace

// Creative mode on a server: a slot that holds something else than the server thinks (the player took an item from the creative inventory, or moved one) is told to it.
void GameSession::syncCreativeSlots() {
    for (int slot = 0; slot < 41; ++slot) {
        const ItemStack& now = inventory_.item(slot);
        ItemStack& known = remoteSlots_[static_cast<std::size_t>(slot)];
        const bool same = now.isEmpty() ? known.isEmpty() : (now.item == known.item && now.count == known.count && now.damage == known.damage);
        if (same) continue;
        if (info_.gameType == 1) {
            remote_->sendCreativeSlot(slot, now);
            known = now;
        } else {
            known = now;  // (in the other modes a click is told to the server when it is made; what differs is corrected by what the server sends)
        }
    }
}

bool GameSession::connectRemote(const std::string& host, int port, const std::string& username, std::string& error, std::optional<std::map<std::string, net::Bytes>> cookies) {
    remote_ = std::make_unique<net::MultiplayerClient>(*registry_);
    if (cookies) remote_->carryCookies(std::move(*cookies));
    remote_->language = services_.options.language;
    remote_->viewDistance = renderDistance();
    {  // the account (a server in online mode asks for it); without a token only a server that does not check accounts can be joined
        net::Account account;
        account.accessToken = services_.accessToken;
        account.profileId = services_.playerUuid;
        account.name = username;
        if (services_.accounts && services_.accounts->current()) {
            account.freshToken = [accounts = services_.accounts](std::string& token, std::string& why) {
                auto r = accounts->token();
                if (r.ok()) token = *r.value;
                else why = r.error.message;
                return r.ok();
            };
        }
        if (!account.accessToken.empty() && account.profileId.empty()) {  // not told who it is: the platform vendor knows
            std::string id, name;
            if (!net::fetchProfile(account.accessToken, id, name, error)) {
                remote_.reset();
                return false;
            }
            account.profileId = id;
            account.name = name;
        }
        remote_->setAccount(account);
    }
    nlohmann::json doc;  // (read once: each of these did it for itself, 30 times 548 KB, and joining stood still for 75 s on a New 3DS, 2026-12-25)
    if (const auto text = readWholeFile(dataRoot_ / "registries.json")) doc = nlohmann::json::parse(text->begin(), text->end(), nullptr, false);
    remote_->setPlayerEntityType(entityTypeNumber(doc, "minecraft:player"));
    remote_->setItemEntityType(entityTypeNumber(doc, "minecraft:item"));
    if (mobs_) remote_->setMobTypes(mobTypeNumbers(doc));
    remote_->setProjectileTypes(projectileTypeNumbers(doc));
    thrownItems_.clear();
    for (std::size_t i = 0; i < sizeof kThrownTypes / sizeof kThrownTypes[0]; ++i) {
        const int type = entityTypeNumber(doc, (std::string("minecraft:") + kThrownTypes[i]).c_str());
        if (const auto item = itemRegistry().find(kThrownItems[i]); type >= 0 && item) thrownItems_[type] = *item;
    }
    remote_->setComponentIds(componentIds(doc));
    remote_->setParticleKinds(particleKinds(doc));
    {
        remote_->setSoundNames(registryNames(doc, "minecraft:sound_event"));
        menuTypeNames_ = registryNames(doc, "minecraft:menu");
        net::RegistryNames names;
        names.particles = registryNames(doc, "minecraft:particle_type");
        names.effects = registryNames(doc, "minecraft:mob_effect");
        names.attributes = registryNames(doc, "minecraft:attribute");
        names.blockEntities = registryNames(doc, "minecraft:block_entity_type");
        names.statTypes = registryNames(doc, "minecraft:stat_type");
        names.customStats = registryNames(doc, "minecraft:custom_stat");
        names.mapDecorations = registryNames(doc, "minecraft:map_decoration_type");
        names.entityTypes = registryNames(doc, "minecraft:entity_type");
        remote_->setRegistryNames(std::move(names));
    }
    std::string biomeError;
    serverBiomes_ = worldgen::BiomeRegistry::load(dataRoot_ / "data" / "minecraft" / "worldgen" / "biome", biomeError);
    if (!serverBiomes_) falcon::log::line("biomes: %s\n", biomeError.c_str());
    models_.setBiomes(serverBiomes_.get());
    if (serverBiomes_) {  // (a chunk's biomes are kept as Falcon's numbers: what grass, rain and music go by)
        remote_->setBiomeIndex([biomes = serverBiomes_](const std::string& name) {
            const worldgen::BiomeId id = biomes->find(name);
            return static_cast<std::uint8_t>(id != worldgen::kNoBiome ? id : biomes->find("plains"));
        });
    }
    physics_.reset();  // the server runs the world: no falling blocks, fire, redstone or random ticks of ours on its chunks
    if (redstone_) redstone_->beClient();  // (it slides the pistons the server moves)
    renderer_.setRemote(true);
    net::setComponentTranslator([this](const std::string& key) { return services_.language.get(key); });  // (the server speaks in translation keys)
    net::RemoteHandler& h = remoteHandler_;
    h.self = [this] {
        net::MoveState s;
        s.x = player_.x;
        s.y = player_.y;
        s.z = player_.z;
        s.yaw = player_.yaw;
        s.pitch = player_.pitch;
        s.onGround = player_.onGround;
        s.horizontalCollision = player_.horizontalCollision;
        return s;
    };
    h.chunk = [this](ChunkPos pos, std::function<std::shared_ptr<Chunk>()> unpack) {
        forgetServerBlocks(pos.x, pos.z);  // (told again after it)
        renderer_.receiveChunk(pos, std::move(unpack));
    };
    h.forget = [this](ChunkPos pos) {
        renderer_.forgetChunk(pos);
        forgetServerBlocks(pos.x, pos.z);
        // The beacons of a chunk that goes are told again if it comes back (the set holds only loaded chunks' places).
        for (auto it = remoteBeacons_.begin(); it != remoteBeacons_.end();) it = chunkOf((*it)[0]) == pos.x && chunkOf((*it)[2]) == pos.z ? remoteBeacons_.erase(it) : std::next(it);
    };
    predictions_ = {};
    h.block = [this](int x, int y, int z, Block b) {
        if (!predictions_.serverSays({x, y, z}, b)) showServerBlock(x, y, z, b);
    };
    h.blockAck = [this](int sequence) {
        predictions_.acknowledge(sequence, [this](const std::array<int, 3>& at, const BlockPredictions::Held& held, bool moveBack) {
            if (renderer_.level().block(at[0], at[1], at[2]) == held.server) return;
            showServerBlock(at[0], at[1], at[2], held.server);
            if (!moveBack) return;
            for (const Aabb& box : collisionShapes().boxes(held.server)) {  // (ClientLevel.syncBlockState: not left inside it)
                if (!box.moved(at[0], at[1], at[2]).intersects(player_.boundingBox())) continue;
                player_.setPosition(held.player[0], held.player[1], held.player[2]);
                break;
            }
        });
    };
    h.beacon = [this](int x, int y, int z) { remoteBeacons_.insert({x, y, z}); };
    h.teleport = [this](double x, double y, double z, double dx, double dy, double dz, float yaw, float pitch, int relative) {
        // PositionMoveRotation.calculateAbsolute: a part that is relative is added to what the player has now.
        predictions_.teleported(remote_->blockSequence());
        if (riding()) {  // (ClientPacketListener.handleMovePlayer: one who sits on something is not moved, only the answer goes out)
            remoteTeleported_ = true;
            return;
        }
        const double nx = (relative & 1) ? player_.x + x : x, ny = (relative & 2) ? player_.y + y : y, nz = (relative & 4) ? player_.z + z : z;
        falcon::log::line("server moved the player %.2f blocks (to %.2f %.2f %.2f)\n", std::sqrt((nx - player_.x) * (nx - player_.x) + (ny - player_.y) * (ny - player_.y) + (nz - player_.z) * (nz - player_.z)), nx, ny, nz);
        player_.setPosition(nx, ny, nz);
        player_.xo = nx;
        player_.yo = ny;
        player_.zo = nz;
        const float yawWas = player_.yaw, pitchWas = player_.pitch;
        if (!(relative & 8)) player_.yaw = player_.yawO = yaw; else player_.yaw += yaw;
        if (!(relative & 16)) player_.pitch = player_.pitchO = pitch; else player_.pitch = std::clamp(player_.pitch + pitch, -90.0f, 90.0f);
        if (relative & 256) turnVelocity(player_.vx, player_.vy, player_.vz, pitchWas - player_.pitch, yawWas - player_.yaw);  // (Relative.ROTATE_DELTA)
        player_.vx = (relative & 32) ? player_.vx + dx : dx;
        player_.vy = (relative & 64) ? player_.vy + dy : dy;
        player_.vz = (relative & 128) ? player_.vz + dz : dz;
        remoteTeleported_ = true;
    };
    h.moveVehicle = [this](double x, double y, double z, float yaw, float pitch) {  // ClientPacketListener.handleMoveVehicle: the server puts the boat that is driven here somewhere
        (void)pitch;
        if (remote_->vehicle() != boatEntity_) return;
        if (!boat_) {  // (a happy ghast or a mount driven here: it is put where the server says)
            if (net::RemotePlayer* e = remote_->entity(boatEntity_)) e->x = e->xo = x, e->y = e->yo = y, e->z = e->zo = z, e->yaw = e->yawO = yaw;
            if (Mob* m = rideSim_ ? rideSim_->find(rideSimMob_) : nullptr) m->x = m->xo = x, m->y = m->yo = y, m->z = m->zo = z, m->vx = m->vy = m->vz = 0.0;
            ghastMotion_ = {};
            remote_->sendMoveVehicle(x, y, z, yaw, 0.0f, false);
            return;
        }
        const double dx = x - boat_->x, dy = y - boat_->y, dz = z - boat_->z;
        if (std::sqrt(dx * dx + dy * dy + dz * dz) > 9.999999747378752E-6) {
            boat_->x = x;
            boat_->y = y;
            boat_->z = z;
            boat_->yaw = yaw;
            if (net::RemotePlayer* e = remote_->entity(boatEntity_)) {
                e->x = e->xo = x;
                e->y = e->yo = y;
                e->z = e->zo = z;
                e->yaw = e->yawO = yaw;
            }
        }
        remote_->sendMoveVehicle(boat_->x, boat_->y, boat_->z, boat_->yaw, 0.0f, boat_->onGround);  // (and either way, where it is is told back)
    };
    h.spawn = [this](const std::string& dimension, const std::optional<net::LastDeath>& death) {  // the login and each respawn: the dimension, and where the player last died (the recovery compass)
        remoteDimension_ = dimensionIndexOf(dimension);
        renderer_.setSkylight(remote_->skylight());
        if (death) lastDeath_ = std::array<int, 3>{death->x, death->y, death->z}, lastDeathDimension_ = dimensionIndexOf(death->dimension);
        else lastDeath_.reset();
    };
    h.newWorld = [this]() {  // the server moved the player to another world: the chunks of the old one go, and the player has to be put somewhere and say it is loaded again
        renderer_.forgetAllChunks();
        // The skins of the world left behind (16 KB each: a lobby's would stay for good); the player's own stays.
        std::erase_if(skinTextures_, [this](const auto& e) { return e.first != localSkinHash_ && e.first != localCapeHash_; });
        remote_->forgetSkins();
        remoteBeacons_.clear();
        predictions_.clear();
        followingSounds_.clear();
        vaults_.clear();
        trialSpawners_.clear();
        storages_.clear();
        blockAnims_.clear();
        crackedBlocks_.clear();
        bolts_.clear();
        weather_ = {};
        loadedSent_ = false;
        remoteTeleported_ = false;
        if (boat_ || ridingEntity_ >= 0) leaveVehicle();
    };
    h.title = [this](const StyledText& text, bool subtitle) { setTitle(toLegacy(text), subtitle); };
    h.titleTimes = [this](int fadeIn, int stay, int fadeOut) { setTitleTimes(fadeIn, stay, fadeOut); };
    h.clearTitles = [this](bool reset) { clearTitles(reset); };
    h.chat = [this](const StyledText& text, const net::ChatSource& from) { remoteChat(text, from); };
    h.health = [this](float health, int food, float saturation) {
        if (health < vitals_.health) {  // hurt: the view tilts for half a second (the server does not say from where)
            invulnerableTime_ = 20;
            hurtTime_ = 10;
            hurtDirection_ = 0.0f;
        }
        vitals_.health = health;
        vitals_.food = food;
        vitals_.saturation = saturation;
        if (health <= 0.0f && !dead_) die();
    };
    h.camera = [this](int entity) { camera_ = entity; };
    h.experience = [this](float progress, int level) {
        vitals_.progress = progress;
        vitals_.level = level;
    };
    h.gameMode = [this](int gameType) { setGameType(gameType); };
    h.gameWon = [this](bool credits) {
        if (credits) creditsRequested_ = true;
        else creditsSeen();
    };
    h.abilities = [this](bool flying, bool mayFly, bool instabuild, bool invulnerable, float flyingSpeed) {
        (void)instabuild;
        (void)invulnerable;
        player_.canFly = mayFly;
        player_.flying = flying && mayFly;
        player_.flySpeed = flyingSpeed;
        lastFlyingSent_ = player_.flying;  // (the server's own word: not told back)
    };
    h.rotate = [this](float yaw, bool relativeYaw, float pitch, bool relativePitch) {
        player_.yaw = player_.yawO = relativeYaw ? player_.yaw + yaw : yaw;
        player_.pitch = player_.pitchO = std::clamp(relativePitch ? player_.pitch + pitch : pitch, -90.0f, 90.0f);
    };
    h.lookAt = [this](bool fromEyes, double x, double y, double z) {  // (Entity.lookAt)
        const double dx = x - player_.x, dy = y - (fromEyes ? player_.eyeY() : player_.y), dz = z - player_.z;
        constexpr double degrees = 180.0 / 3.14159265358979323846;
        player_.yaw = player_.yawO = static_cast<float>(std::atan2(dz, dx) * degrees) - 90.0f;
        player_.pitch = player_.pitchO = std::clamp(static_cast<float>(-std::atan2(dy, std::sqrt(dx * dx + dz * dz)) * degrees), -90.0f, 90.0f);
    };
    h.inventorySlot = [this](int slot, const ItemStack& stack) {
        if (slot < 0 || slot >= 41) return;
        inventory_.item(slot) = stack;
        remoteSlots_[static_cast<std::size_t>(slot)] = stack;  // (the server knows it: nothing to tell back)
    };
    // The player's own menu: a click in survival or adventure is played out here at once and told to the server, which does the same and corrects what differs (creative
    // mode tells the server slot by slot instead); closing the menu is told too.
    inventoryMenu_->onClicked = [this](int slot, int button, ClickType type, const std::vector<std::pair<int, ItemStack>>& changed, const ItemStack& carried) {
        if (info_.gameType == 1 || !remote_ || !remote_->inPlay()) return;
        remote_->sendContainerClick(0, slot, button, static_cast<int>(type), changed, carried);
    };
    inventoryMenu_->onRemoved = [this] {
        if (remote_ && remote_->inPlay()) remote_->sendContainerClose(0);
    };
    // A container that the server opens: if it is one that can be shown, a menu for it (whose clicks are told to the server) and a window; otherwise it is closed again at once.
    h.openContainer = [this](int id, int menuType, const StyledText& title) {
        RemoteMenuKind kind;
        int rows = 0;
        if (menuType >= 0 && static_cast<std::size_t>(menuType) < menuTypeNames_.size() && menuTypeNames_[static_cast<std::size_t>(menuType)] == "lectern") {
            serverLectern_ = ServerLectern{id, {}, 0};  // (its reader opens with the book: the window's one slot)
            return;
        }
        if (menuType < 0 || static_cast<std::size_t>(menuType) >= menuTypeNames_.size() || !remoteMenuKindOf(menuTypeNames_[static_cast<std::size_t>(menuType)], kind, rows)) {
            if (remote_) remote_->sendContainerClose(id);
            addChatMessage("\xC2\xA7" "7Firecrest cannot show this kind of window yet.");
            return;
        }
        openServerMenu(kind, rows, id, plainText(title));
        if (menuTypeNames_[static_cast<std::size_t>(menuType)] == "jukebox") remoteMenu_->jukebox = true, remoteMenu_->setData(0, -1);
    };
    h.containerContent = [this](int id, const std::vector<ItemStack>& items, const ItemStack& carried) {
        if (serverLectern_ && serverLectern_->container == id) {
            const bool open = !serverLectern_->book.isEmpty();
            serverLectern_->book = items.empty() ? ItemStack() : items[0];
            if (!open && !serverLectern_->book.isEmpty()) lectern_ = LecternRequest{};
            return;
        }
        if (!remoteMenuOpen_ || remoteMenu_->containerId() != id) return;
        for (std::size_t i = 0; i < items.size(); ++i) {
            const int inventorySlot = remoteMenu_->setFromServer(static_cast<int>(i), items[i]);
            if (inventorySlot >= 0 && inventorySlot < 41) remoteSlots_[static_cast<std::size_t>(inventorySlot)] = items[i];
        }
        remoteMenu_->setCarried(carried);
    };
    h.containerSlot = [this](int id, int slot, const ItemStack& stack) {
        if (!remoteMenuOpen_ || remoteMenu_->containerId() != id) return;
        const int inventorySlot = remoteMenu_->setFromServer(slot, stack);
        if (inventorySlot >= 0 && inventorySlot < 41) remoteSlots_[static_cast<std::size_t>(inventorySlot)] = stack;
    };
    h.merchantOffers = [this](const net::TradeOffers& offers) {  // a villager's window: the offers and its level
        if (!remoteMenuOpen_ || remoteMenu_->containerId() != offers.containerId || remoteMenu_->kind() != RemoteMenuKind::Merchant) return;
        remoteMenu_->offers = offers.offers;
        remoteMenu_->traderLevel = offers.level;
        remoteMenu_->traderXp = offers.xp;
        remoteMenu_->showProgress = offers.showProgress;
    };
    h.containerData = [this](int id, int index, int value) {
        if (serverLectern_ && serverLectern_->container == id && index == 0) serverLectern_->page = value;
        if (remoteMenuOpen_ && remoteMenu_->containerId() == id) remoteMenu_->setData(index, value);
    };
    h.containerClose = [this](int id) {
        if (serverLectern_ && serverLectern_->container == id) {
            serverLectern_.reset();
            containerCloseRequested_ = true;
        }
        if (remoteMenuOpen_ && remoteMenu_->containerId() == id) {
            remoteMenuOpen_ = false;
            containerCloseRequested_ = true;
        }
    };
    h.cursor = [this](const ItemStack& stack) {
        if (remoteMenuOpen_) remoteMenu_->setCarried(stack);
        else inventoryMenu_->setCarried(stack);
    };
    h.selfFlags = [this](int flags) { selfOnFire_ = (flags & 1) != 0; };
    h.sound = [this](const std::string& event, int source, double x, double y, double z, float volume, float pitch) {
        const std::array<double, 3> at = {x, y, z};
        playWorldSound(event, static_cast<SoundSource>(std::clamp(source, 0, kSoundSourceCount - 1)), volume, pitch, &at);
    };
    h.levelEvent = [this](int type, int x, int y, int z, int data) {
        if (type != 2001) return serverLevelEvent(type, x, y, z, data);  // LevelEvent PARTICLES_DESTROY_BLOCK: the break sound of the block, and its particles
        const Block broken = static_cast<Block>(data);
        if (registry_->isAir(broken)) return;
        particles_.blockBroken(broken, x, y, z, services_.options.particles);
        const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
        const BlockType& type_ = registry_->type(broken);
        playBlockSound(broken, "break", breakOrPlaceMix(type_.soundVolume, type_.soundPitch), SoundSource::Blocks, &where);
    };
    h.heldSlot = [this](int slot) {
        inventory_.setSelected(slot);
        lastHeldSent_ = inventory_.selected;
    };
    h.disconnect = [this](const std::string& why) {
        falcon::log::line("left the server: %s\n", why.c_str());
        addChatMessage("\xC2\xA7" "cDisconnected: " + why);
        remoteLost_ = why;
    };
    h.transfer = [this](const std::string& to, int at) { transferTo_ = to + ":" + std::to_string(at); };
    h.dialog = [this](const NbtTag& dialog) { dialog_ = std::make_shared<const nlohmann::json>(dialogJson(dialog)); };
    h.dialogGone = [this] {
        dialog_.reset();
        dialogClosed_ = true;
    };
    h.chunkBiomes = [this](ChunkPos pos, std::shared_ptr<const BiomeGrid> biomes) { renderer_.setChunkBiomes(pos, std::move(biomes)); };
    h.transientBlock = [this](int x, int y, int z, Block b) {
        if (!renderer_.level().isLoaded(x, z)) return;
        std::erase_if(landedBlocks_, [&](const LandedBlock& l) { return l.pos == std::array<int, 3>{x, y, z}; });
        const std::uint32_t asked = renderer_.meshAsked(x, y, z);  // (gone with the first mesh made from now on)
        landedBlocks_.push_back({{x, y, z}, renderer_.meshShows(x, y, z, asked) ? asked + 1 : asked, gameTime_ + 20, b});  // (TransientBlock.DEFAULT_TIME_TO_LIVE: a second)
    };
    setServerHandlers();
    remote_->start(host, port, username);
    falcon::log::line("connecting to %s:%d as %s\n", host.c_str(), port, username.c_str());
    return true;
}

bool GameSession::remoteBox(const net::RemotePlayer& p, Aabb& box) const {
    if (remote_->isPlayerEntity(p)) {
        box = {p.x - 0.3, p.y, p.z - 0.3, p.x + 0.3, p.y + (p.sneaking ? 1.5 : 1.8), p.z + 0.3};
        return true;
    }
    const std::string* type = remote_->mobName(p.type);
    const MobSpecies* species = type != nullptr ? mobSpecies(*type) : nullptr;
    if (species == nullptr) return false;
    static Mob body;  // (only its size is asked for; making one anew for every entity of every frame is dear)
    body.species = species;
    body.x = p.x, body.y = p.y, body.z = p.z;
    body.growth = net::remoteBaby(*type, p) ? -1 : 0;
    body.size = net::remoteSize(*type, p);
    body.phantomSize = *type == "phantom" ? std::clamp(p.look(16), 0, 64) : 0;
    body.puff = *type == "pufferfish" ? std::clamp(p.look(17), 0, 2) : 0;
    const bool shulker = *type == "shulker";
    body.attach = shulker ? p.look(16) : 0;
    body.peek = shulker ? static_cast<float>(p.look(17)) * 0.01f : 0.0f;
    body.fitSize();
    box = body.box();
    return true;
}

// What pushes the player on a server is worked out here, as the game does (LivingEntity.pushEntities, AbstractBoat.tick): the server only moves the others.
// ponytail: the team rule of a mob in a team is not asked, only a player's.
void GameSession::pushedByRemotes() {
    if (info_.gameType == 3 || remote_->vehicle() >= 0 || sleeping() || player_.wasOnClimbable()) return;
    const Aabb own = player_.boundingBox();
    const net::TeamInfo* mine = remote_->teamOfPlayer(services_.playerName);
    for (const auto& [id, p] : remote_->players()) {
        if (std::abs(p.x - player_.x) > 4.0 || std::abs(p.z - player_.z) > 4.0) continue;
        const bool player = remote_->isPlayerEntity(p);
        const std::string* type = player ? nullptr : remote_->mobName(p.type);
        if (!player && type == nullptr) continue;
        const std::string_view kind = type != nullptr ? std::string_view(*type) : std::string_view();
        const bool boat = kind.ends_with("_boat") || kind.ends_with("_raft");
        if (kind == "bat" || kind == "parrot" || kind == "armor_stand" || kind == "vex" || kind == "ender_dragon" || kind.ends_with("minecart") || kind.ends_with("_cushion") || kind == "end_crystal" ||
            kind == "evoker_fangs" || kind == "leash_knot") continue;
        Aabb box{};
        if (!remoteBox(p, box)) continue;
        if (boat) box.minX -= 0.2, box.maxX += 0.2, box.minZ -= 0.2, box.maxZ += 0.2, box.minY += 0.01, box.maxY -= 0.01;
        if (!box.intersects(own) || (boat && player_.y > p.y)) continue;
        if (p.dying) continue;  // (LivingEntity.isPushable: the dead push nobody, nor do spectators)
        if (player) {
            const net::TabEntry* listed = remote_->tabEntry(p.id);
            if (listed != nullptr && listed->gameMode == 3) continue;
            const net::TeamInfo* theirs = listed != nullptr ? remote_->teamOfPlayer(listed->name) : nullptr;
            if (!teamsPush(mine != nullptr ? mine->collisionRule : "always", theirs != nullptr ? theirs->collisionRule : "always", mine != nullptr && mine == theirs)) continue;
        }
        const std::array<double, 2> push = entityPush(player_.x - p.x, player_.z - p.z);
        const double times = player ? 2.0 : 1.0;  // (each of two players pushes both)
        player_.vx += push[0] * times, player_.vz += push[1] * times;
    }
}

// Skins that finished downloading are put on the graphics card (here, where there is a context), and the account's own skin is noted (wearOwnSkin).
// What a click hits (MultiPlayerGameMode.attack, the reference game.pick): the nearest of the players and mobs whose box the line from the eye meets within reach. A player's box is 0.6 wide
// and 1.8 high (1.5 sneaking), a mob's is its type's; arrows in the air are not hit.
int GameSession::entityUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance) const {
    if (!remote_) return -1;
    int found = -1;
    double best = maxDistance;
    for (const auto& [id, p] : remote_->players()) {
        double halfWidth = 0.0, height = 0.0;
        double half[3] = {0.0, 0.0, 0.0};  // for a thing hung on a wall: the box is round its position (HangingEntity)
        bool hanging = false;
        if (remote_->isPlayerEntity(p)) {
            halfWidth = 0.3;
            height = p.sneaking ? 1.5 : 1.8;
        } else {
            const std::string* type = remote_->mobName(p.type);
            float w = 0.0f, h = 0.0f;
            if (type != nullptr && (*type == "item_frame" || *type == "glow_item_frame" || *type == "painting")) {
                double across = 0.75, up = 0.75;  // a frame is 12 pixels square; a painting is as big as its variant says
                if (*type == "painting") {
                    const net::PaintingVariantInfo* variant = remote_->paintingVariant(p.variant);
                    if (variant == nullptr) continue;
                    across = variant->width;
                    up = variant->height;
                }
                const bool onX = p.data == 4 || p.data == 5, onY = p.data == 0 || p.data == 1;  // (west and east walls: flat in x; floor and ceiling: flat in y)
                const double thin = 0.03125;  // (a sixteenth of a block thick, round the position)
                if (onX) { half[0] = thin; half[1] = up / 2.0; half[2] = across / 2.0; }
                else if (onY) { half[0] = across / 2.0; half[1] = thin; half[2] = up / 2.0; }
                else { half[0] = across / 2.0; half[1] = up / 2.0; half[2] = thin; }
                hanging = true;
            } else if (type != nullptr && *type == "interaction") {
                halfWidth = p.boxWidth / 2.0;
                height = p.boxHeight;
            } else if (type == nullptr || !MobRenderer::attackable(*type)) {
                continue;
            } else {
                if (*type == "armor_stand" && (p.standFlags & 16) != 0) continue;  // (a marker has no box)
                Aabb box{};
                if (remoteBox(p, box)) w = static_cast<float>(box.maxX - box.minX), h = static_cast<float>(box.maxY - box.minY);
                else if (!MobRenderer::sizeOf(*type, w, h)) continue;
                halfWidth = static_cast<double>(w) / 2.0;
                height = static_cast<double>(h);
            }
        }
        const double px = p.xo + (p.x - p.xo) * partialTick_, py = p.yo + (p.y - p.yo) * partialTick_, pz = p.zo + (p.z - p.zo) * partialTick_;
        const double lo[3] = {hanging ? px - half[0] : px - halfWidth, hanging ? py - half[1] : py, hanging ? pz - half[2] : pz - halfWidth};
        const double hi[3] = {hanging ? px + half[0] : px + halfWidth, hanging ? py + half[1] : py + height, hanging ? pz + half[2] : pz + halfWidth};
        double tNear = 0.0, tFar = best;
        bool hit = true;
        for (int axis = 0; axis < 3 && hit; ++axis) {  // the slabs of the box
            if (std::abs(look[static_cast<std::size_t>(axis)]) < 1.0e-9) {
                if (eye[static_cast<std::size_t>(axis)] < lo[axis] || eye[static_cast<std::size_t>(axis)] > hi[axis]) hit = false;
                continue;
            }
            double t0 = (lo[axis] - eye[static_cast<std::size_t>(axis)]) / look[static_cast<std::size_t>(axis)];
            double t1 = (hi[axis] - eye[static_cast<std::size_t>(axis)]) / look[static_cast<std::size_t>(axis)];
            if (t0 > t1) std::swap(t0, t1);
            tNear = std::max(tNear, t0);
            tFar = std::min(tFar, t1);
            if (tNear > tFar) hit = false;
        }
        if (hit && tNear < best) {
            best = tNear;
            found = id;
        }
    }
    if (found >= 0 && distance != nullptr) *distance = best;
    return found;
}

// FALCON_TEST_MOBS=zombie,pig,sheep: a row of those mobs five blocks in front of the player, walking on the spot, for a look at the models and pictures (a test aid).
void GameSession::renderTestMobs(const std::array<double, 3>& camPos) {
    static const char* const list = std::getenv("FALCON_TEST_MOBS");
    if (list == nullptr || !mobs_ || !ready_) return;
    std::string names = list;
    double x = 0.0;
    const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0;
    const double forwardX = -std::sin(yaw), forwardZ = std::cos(yaw), rightX = std::cos(yaw), rightZ = std::sin(yaw);
    std::size_t at = 0;
    int count = 0;
    for (const char c : names) count += c == ',' ? 1 : 0;
    x = -1.6 * count / 2.0;
    while (at <= names.size()) {
        std::size_t end = names.find(',', at);
        if (end == std::string::npos) end = names.size();
        const std::string type = names.substr(at, end - at);
        at = end + 1;
        if (type.empty()) continue;
        if (type.compare(0, 6, "frame:") == 0) {  // frame:diamond (a frame with that item in it)
            const auto item = itemRegistry().find(type.substr(6));
            const std::array<double, 3> middle = {player_.x + forwardX * 4.5 + rightX * x, player_.y + 1.0, player_.z + forwardZ * 4.5 + rightZ * x};
            const Texture2D* icon = nullptr;
            if (item) {
                const int key = static_cast<int>(*item);
                auto found = frameIcons_.find(key);
                if (found == frameIcons_.end()) {
                    const Image picture = itemIcons_.render(ItemStack(*item, 1), 32);
                    found = frameIcons_.emplace(key, picture.empty() ? nullptr : std::make_unique<Texture2D>(picture, FilterMode::Nearest)).first;
                }
                icon = found->second.get();
            }
            mobs_->renderItemFrame(renderer_.viewProjection(), camPos, false, middle, player_.yaw + 180.0f, icon, static_cast<int>(playerAgeTicks_ / 20.0) & 7, {1.0f, 1.0f, 1.0f});
            x += 1.6;
            continue;
        }
        if (type.compare(0, 9, "painting:") == 0) {  // painting:kebab:1:1 (the picture, its width and height in blocks)
            const std::size_t c1 = type.find(':', 9), c2 = c1 == std::string::npos ? c1 : type.find(':', c1 + 1);
            if (c2 != std::string::npos) {
                const std::array<double, 3> middle = {player_.x + forwardX * 4.5 + rightX * x, player_.y + 1.0, player_.z + forwardZ * 4.5 + rightZ * x};
                mobs_->renderPainting(renderer_.viewProjection(), camPos, type.substr(9, c1 - 9), std::atoi(type.c_str() + c1 + 1), std::atoi(type.c_str() + c2 + 1), middle, player_.yaw + 180.0f, {1.0f, 1.0f, 1.0f});
            }
            x += 1.6;
            continue;
        }
        MobPose mob;
        mob.position = {player_.x + forwardX * 4.5 + rightX * x, player_.y, player_.z + forwardZ * 4.5 + rightZ * x};
        mob.bodyYaw = player_.yaw + 180.0f - 25.0f;  // (facing the player, turned a little)
        mob.walkPosition = static_cast<float>(playerAgeTicks_ + partialTick_) * 0.6f;
        mob.walkSpeed = 0.8f;
        mob.ageTicks = playerAgeTicks_ + partialTick_;
        mobs_->render(renderer_.viewProjection(), camPos, type, mob);
        x += 1.6;
    }
}

std::string GameSession::enchantmentName(int id, int level) const {
    const std::string* name = remote_ ? remote_->enchantmentName(id) : nullptr;
    const auto local = remote_ ? nullptr : currentEnchantments();  // (played here: the clue is a place in the table's list)
    if (local && id >= 0 && id < static_cast<int>(local->tableOrder().size())) name = &local->tableOrder()[static_cast<std::size_t>(id)];
    if (name == nullptr) return "?";
    std::string path = *name;
    if (path.compare(0, 10, "minecraft:") == 0) path.erase(0, 10);
    std::string text = services_.language.get("enchantment.minecraft." + path);
    if (level != 1 || path == "channeling") text += " " + services_.language.get("enchantment.level." + std::to_string(level));
    return text;
}

// FALCON_TEST_CONTAINER=generic_9x3 (or furnace, crafting, hopper, generic_3x3, shulker_box, ...): once the world is ready a container of that kind opens with a few stacks in it
// and its fire burning, as if a server had opened it (a test aid, to see the windows).
void GameSession::openTestContainer() {
    static const char* const kind = std::getenv("FALCON_TEST_CONTAINER");
    static bool done = false;
    if (kind == nullptr || done || !ready_ || remote_) return;
    done = true;
    RemoteMenuKind menuKind;
    int rows = 0;
    if (!remoteMenuKindOf(kind, menuKind, rows)) return;
    const bool table = menuKind == RemoteMenuKind::Crafting;  // (as a crafting table here: the console look's crafting screen)
    remoteMenu_ = std::make_unique<RemoteMenu>(inventoryMenu_->player(), menuKind, rows, 1, nullptr, table);
    const char* const things[] = {"stone", "oak_planks", "diamond", "iron_ingot", "coal", "apple", "cobblestone", "stick", "torch"};
    for (int i = 0; !table && i < remoteMenu_->containerSlots() && i < 9; ++i) {
        if (const auto item = itemRegistry().find(things[i])) remoteMenu_->setFromServer(i, ItemStack(*item, 8 + i * 7));
    }
    remoteMenu_->setData(0, 120);
    remoteMenu_->setData(1, 200);
    remoteMenu_->setData(2, 80);
    remoteMenu_->setData(3, 200);
    if (menuKind == RemoteMenuKind::Merchant) {  // nine offers, to see the list, the scroller and the level
        const char* const names[] = {"stone", "oak_planks", "diamond", "iron_ingot", "coal", "apple", "cobblestone", "stick", "torch"};
        for (int i = 0; i < 9; ++i) {
            net::TradeOffer offer;
            const auto a = itemRegistry().find(names[i]), b = itemRegistry().find(names[(i + 3) % 9]), c = itemRegistry().find(names[(i + 5) % 9]);
            if (!a || !b || !c) continue;
            offer.costA = ItemStack(*a, 3 + i);
            if (i % 2 == 0) offer.costB = ItemStack(*b, 1 + i % 3);
            offer.result = ItemStack(*c, 1 + i % 4);
            offer.outOfStock = i == 4;
            offer.demand = i == 2 ? 2 : 0;
            offer.priceMultiplier = 0.05f;
            remoteMenu_->offers.push_back(offer);
        }
        remoteMenu_->traderLevel = 2;
        remoteMenu_->traderXp = 40;
        remoteMenu_->showProgress = true;
    }
    if (menuKind == RemoteMenuKind::Anvil) remoteMenu_->setData(0, 7);  // what putting these together costs
    if (menuKind == RemoteMenuKind::Beacon) {  // a full pyramid, speed and regeneration chosen
        remoteMenu_->setData(0, 4);
        remoteMenu_->setData(1, 1);
        remoteMenu_->setData(2, 10);
    }
    if (menuKind == RemoteMenuKind::Enchanting) {
        remoteMenu_->setData(0, 5);
        remoteMenu_->setData(1, 15);
        remoteMenu_->setData(2, 30);
    }
    remoteMenuTitle_ = kind;
    remoteMenuOpen_ = true;
    containerOpenRequested_ = true;
}

// The picture of a cape by its hash (downloaded already), or, with FALCON_TEST_CAPE=<a 64x32 png>, that one for every body that has no cape (a test aid, to see the cape).
const Texture2D* GameSession::capeFor(const std::string& hash) {
    if (!hash.empty()) {
        if (const auto texture = skinTextures_.find(hash); texture != skinTextures_.end()) return texture->second.get();
    }
    static const char* const path = std::getenv("FALCON_TEST_CAPE");
    if (path == nullptr) return nullptr;
    if (!testCape_) {
        std::ifstream in(path, std::ios::binary);
        const std::vector<unsigned char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        if (const auto image = decodePng(bytes)) testCape_ = std::make_unique<Texture2D>(*image, FilterMode::Nearest);
    }
    return testCape_.get();
}

void GameSession::pumpSkins() {
    pumpHeadSkins();
    std::vector<net::SkinFetcher::Done> done;
    if (remote_) done = remote_->takeSkins();
    if (localSkins_) {
        std::vector<net::SkinFetcher::Done> mine = localSkins_->takeFinished();
        for (net::SkinFetcher::Done& d : mine) done.push_back(std::move(d));
    }
    for (const net::SkinFetcher::Done& d : done) {
        skinTextures_[d.hash] = std::make_unique<Texture2D>(d.image, FilterMode::Nearest);
        skinSlim_[d.hash] = d.slim;
        if (localSkins_) {
            if (const auto own = localSkins_->profileSkin(services_.playerUuid)) {
                if (d.cape && own->capeHash == d.hash) {
                    localCapeHash_ = d.hash;
                } else if (!d.cape && own->hash == d.hash) {
                    localSkinHash_ = d.hash;
                }
            }
        }
    }
}

void GameSession::pumpRemote() {
    if (!remote_) return;
    renderer_.beginBatch();  // (every block the server changed since the last frame is lit and meshed once, not one after the other)
    remote_->pump(remoteHandler_);
    renderer_.endBatch();
    {  // the items lying about, as the server has them, in the place where the world's own items are drawn from
        std::vector<ItemEntity>& items = itemEntities_.items();
        items.clear();
        for (const auto& [id, item] : remote_->items()) {
            if (item.stack.isEmpty()) continue;
            ItemEntity e;
            e.stack = item.stack;
            e.x = item.x;
            e.y = item.y;
            e.z = item.z;
            e.xo = item.xo;
            e.yo = item.yo;
            e.zo = item.zo;
            e.age = item.age;
            e.id = id;
            e.onGround = item.onGround;
            e.pickupDelay = 0;
            e.bobOffset = static_cast<float>(id % 628) * 0.01f;
            items.push_back(e);
        }
        for (const auto& [id, thing] : remote_->players()) {  // an ender pearl, a snowball ... in the air: the item it is
            const auto item = thrownItems_.find(thing.type);
            if (item == thrownItems_.end()) continue;
            ItemEntity e;
            e.stack = thing.stack.isEmpty() ? ItemStack(item->second, 1) : thing.stack;
            e.x = thing.x;
            e.y = thing.y;
            e.z = thing.z;
            e.xo = thing.xo;
            e.yo = thing.yo;
            e.zo = thing.zo;
            e.age = 0;
            e.id = id;
            e.pickupDelay = 0;
            const std::string* kind = remote_->mobName(thing.type);
            e.thrownScale = kind == nullptr ? 1.0f : *kind == "fireball" ? 3.0f : *kind == "small_fireball" ? 0.75f : 1.0f;  // (ThrownItemRenderer: a ghast's ball is three times as big)
            items.push_back(e);
        }
    }
    if (remote_->closed() && remoteLost_.empty()) remoteLost_ = remote_->closeReason();
    // The world is on the screen: the server may now take the player's movement (ServerboundPlayerLoadedPacket).
    if (ready_ && !loadedSent_ && remote_->inPlay() && remoteTeleported_) {
        remote_->sendPlayerLoaded();
        loadedSent_ = true;
    }
}

// What LocalPlayer.tick says to the server: the keys when they changed, the sprint, the position, and that the tick is over.
std::string GameSession::toLegacyText(const StyledText& text) { return toLegacy(text); }

void GameSession::tellRemoteOptions() {
    const GameOptions& o = services_.options;
    remote_->chatShown = static_cast<int>(o.chatVisibility);
    remote_->chatColors = o.chatColors;
    remote_->skinParts = 0;
    for (std::size_t i = 0; i < o.modelParts.size(); ++i) remote_->skinParts = static_cast<std::uint8_t>(remote_->skinParts | (o.modelParts[i] ? 1 << i : 0));
    remote_->rightHanded = o.mainHandRight;
    remote_->particles = static_cast<int>(o.particles);
    remote_->viewDistance = renderDistance();
}

void GameSession::sendRemoteTick(const PlayerInput& input, bool riding, const BoatBody* steered) {
    if (!remote_ || !remote_->inPlay() || !remoteTeleported_) return;
    tellRemoteOptions();
    remote_->sendInformationChanges();
    const int flags = (input.forward ? 1 : 0) | (input.backward ? 2 : 0) | (input.left ? 4 : 0) | (input.right ? 8 : 0) | (input.jump ? 16 : 0) | (input.shift ? 32 : 0) | (input.sprint ? 64 : 0);
    if (flags != lastInputFlags_) {
        remote_->sendInput(flags);
        lastInputFlags_ = flags;
    }
    if (player_.sprinting != lastSprintSent_) {
        remote_->sendSprint(player_.sprinting);
        lastSprintSent_ = player_.sprinting;
    }
    if (inventory_.selected != lastHeldSent_) {  // (LocalPlayer: the server is told when the hotbar slot in the hand changes)
        remote_->sendHeldSlot(inventory_.selected);
        lastHeldSent_ = inventory_.selected;
    }
    if (player_.flying != lastFlyingSent_) {  // (LocalPlayer.onUpdateAbilities: a double jump in a lobby that allows flight; unsaid, the server takes it for cheating)
        remote_->sendFlying(player_.flying);
        lastFlyingSent_ = player_.flying;
    }
    if (player_.startedGliding) remote_->sendFallFlying();  // (LocalPlayer.aiStep: START_FALL_FLYING)
    syncCreativeSlots();
    if (riding) {  // ClientboundSetPassengers: the rider's position is the vehicle's; the server is told only how it looks round, and the vehicle's place when the rider steers it
        remote_->sendRotation(player_.yaw, player_.pitch, player_.onGround, player_.horizontalCollision);
        if (steered != nullptr) remote_->sendMoveVehicle(steered->x, steered->y, steered->z, steered->yaw, 0.0f, steered->onGround);
        remote_->sendTickEnd();
        remote_->tickPlayers();
        return;
    }
    if (camera_ != 0) {  // (looking through another's eyes: the server moves the body along)
        remote_->sendTickEnd();
        remote_->tickPlayers();
        return;
    }
    net::MoveState state;
    state.x = player_.x;
    state.y = player_.y;
    state.z = player_.z;
    state.yaw = player_.yaw;
    state.pitch = player_.pitch;
    state.onGround = player_.onGround;
    state.horizontalCollision = player_.horizontalCollision;
    remote_->sendMovement(state);
    remote_->sendTickEnd();
    remote_->tickPlayers();
    pushedByRemotes();
}

bool GameSession::riding() const {
    return remote_ && remoteTeleported_ && remote_->vehicle() >= 0 && remote_->players().count(remote_->vehicle()) != 0;
}

// The player gets off (the server said so, or the vehicle is gone): the boat is no longer this machine's to move.
void GameSession::leaveVehicle() {
    if (remote_) remote_->setControlledEntity(-1);
    boat_.reset();
    rideSim_.reset();
    boatEntity_ = -1;
    ridingEntity_ = -1;
    player_.vx = player_.vy = player_.vz = 0.0;
}

void GameSession::clampRiderYaw(float boatYaw) {
    const auto wrap = [](float degrees) {
        float d = std::fmod(degrees, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    const float relative = wrap(player_.yaw - boatYaw);
    const float clamped = std::clamp(relative, -105.0f, 105.0f);
    player_.yawO += clamped - relative;
    player_.yaw += clamped - relative;
}

// Entity.rideTick for the local player, with the order of the game: the boat moves (and its paddles are told), then the rider is put on the seat and turned along with the boat,
// then the tick's packets go out.
void GameSession::tickRiding(const PlayerInput& input) {
    const int id = remote_->vehicle();
    net::RemotePlayer* vehicle = remote_->entity(id);
    if (vehicle == nullptr) return;
    const std::string* type = remote_->mobName(vehicle->type);
    const auto ends = [type](const char* tail) {
        const std::string t = tail;
        return type != nullptr && type->size() >= t.size() && type->compare(type->size() - t.size(), t.size(), t) == 0;
    };
    const bool isBoat = ends("_boat") || ends("_raft"), isRaft = ends("_raft");
    int index = 0, count = 1;
    if (const std::vector<int>* riders = remote_->passengersOf(id)) {
        count = static_cast<int>(riders->size());
        const auto self = std::find(riders->begin(), riders->end(), remote_->selfEntity());
        index = self == riders->end() ? 0 : static_cast<int>(self - riders->begin());
    }
    const bool steering = isBoat && index == 0;  // (the first rider of a boat drives it)
    const bool flying = type != nullptr && *type == "happy_ghast" && index == 0;  // (and of a happy ghast: LivingEntity.isControlledByLocalInstance)
    // (and of a saddled horse, donkey, mule or camel or camel husk, or a pig or strider whose rider holds its stick: getControllingPassenger)
    const std::string kind = type != nullptr ? *type : std::string();
    const std::string holding = inventory_.selectedItem().isEmpty() ? std::string() : inventory_.selectedItem().type().name;
    const bool walking = index == 0 && !isBoat && !vehicle->equipment[7].isEmpty() &&
                         ((horseFamily(kind) && !isLlama(kind)) || (kind == "pig" && holding == "carrot_on_a_stick") || (kind == "strider" && holding == "warped_fungus_on_a_stick"));
    if (id != ridingEntity_) {  // ClientPacketListener.handleSetEntityPassengersPacket: boarding a boat turns the player to the way it points
        ridingEntity_ = id;
        if (isBoat) player_.yaw = player_.yawO = vehicle->yaw;
    }
    player_.xo = player_.x;
    player_.yo = player_.y;
    player_.zo = player_.z;
    player_.yawO = player_.yaw;
    player_.pitchO = player_.pitch;
    player_.vx = player_.vy = player_.vz = 0.0;
    BoatBody seatBody;  // where the vehicle is: the rider's seat is worked out from it
    if (steering) {
        if (!boat_ || boatEntity_ != id) {
            boat_.emplace();
            boat_->x = vehicle->x;
            boat_->y = vehicle->y;
            boat_->z = vehicle->z;
            boat_->yaw = vehicle->yaw;
            boatEntity_ = id;
            remote_->setControlledEntity(id);
        }
        BoatInput keys;
        keys.left = input.left;
        keys.right = input.right;
        keys.up = input.forward;
        keys.down = input.backward;
        boat_->tick(renderer_.level(), keys);
        vehicle->xo = vehicle->x;  // (the frames between two ticks draw it from where it was)
        vehicle->yo = vehicle->y;
        vehicle->zo = vehicle->z;
        vehicle->yawO = vehicle->yaw;
        vehicle->x = boat_->x;
        vehicle->y = boat_->y;
        vehicle->z = boat_->z;
        vehicle->yaw = boat_->yaw;
        remote_->sendPaddleBoat(boat_->paddleLeft, boat_->paddleRight);
        seatBody = *boat_;
    } else {
        if (boat_) {  // someone else sits first now
            remote_->setControlledEntity(-1);
            boat_.reset();
            boatEntity_ = -1;
        }
        if (flying) {  // a harnessed happy ghast flown from here, as in a world of this machine's own (Mobs::tickRidden), its moves told to the server
            if (boatEntity_ != id) {
                boatEntity_ = id;
                ghastMotion_ = {};
                remote_->setControlledEntity(id);
            }
            const std::array<double, 3> push = happyGhastPush(player_.yaw, player_.pitch, (input.forward ? 1.0f : 0.0f) - (input.backward ? 1.0f : 0.0f),
                                                               (input.left ? 1.0f : 0.0f) - (input.right ? 1.0f : 0.0f), input.jump);
            for (int a = 0; a < 3; ++a) ghastMotion_[a] += push[a];
            const Aabb box{vehicle->x - 2.0, vehicle->y, vehicle->z - 2.0, vehicle->x + 2.0, vehicle->y + 4.0, vehicle->z + 2.0};
            const std::array<double, 3> moved = collideAabb(renderer_.level(), box, ghastMotion_[0], ghastMotion_[1], ghastMotion_[2]);
            vehicle->xo = vehicle->x, vehicle->yo = vehicle->y, vehicle->zo = vehicle->z, vehicle->yawO = vehicle->yaw;
            vehicle->x += moved[0], vehicle->y += moved[1], vehicle->z += moved[2];
            for (int a = 0; a < 3; ++a) ghastMotion_[a] = (moved[a] != ghastMotion_[a] ? 0.0 : ghastMotion_[a]) * 0.91;
            float turn = std::fmod(player_.yaw - vehicle->yaw + 540.0f, 360.0f) - 180.0f;
            vehicle->yaw += std::clamp(turn, -10.0f, 10.0f);
            seatBody.onGround = false;  // (it flies)
        } else if (walking) {
            Mob* m = rideSim_ && boatEntity_ == id ? rideSim_->find(rideSimMob_) : nullptr;
            if (m == nullptr) {
                rideSim_ = std::make_unique<Mobs>(MobsHost{});
                const bool easing = vehicle->lerpSteps > 0;  // (where the server last put it, not where the easing there has got to)
                m = rideSim_->spawn(kind, easing ? vehicle->sx : vehicle->x, easing ? vehicle->sy : vehicle->y, easing ? vehicle->sz : vehicle->z, true);
                if (m == nullptr) return;
                rideSimMob_ = m->id;
                m->saddled = m->horseTamed = true;
                m->yaw = vehicle->yaw;
                if (vehicle->moveSpeed > 0.0) m->rideSpeed = static_cast<float>(vehicle->moveSpeed);  // (its own speed and jump, as the server tells them)
                if (vehicle->jumpStrength > 0.0) m->rideJump = static_cast<float>(vehicle->jumpStrength);
                boatEntity_ = id;
                remote_->setControlledEntity(id);
            }
            if (vehicle->boostTicks > 0) {  // ItemBasedSteering.onSynced: the server boosted it; the boost runs here, where it is moved
                m->boostTotal = m->boostTime = vehicle->boostTicks;
                vehicle->boostTicks = 0;
            }
            MobTick in;
            in.level = &renderer_.level();
            in.player = {player_.x, player_.y, player_.z};
            in.playerYaw = player_.yaw;
            in.playerPitch = player_.pitch;
            in.playerHolding = holding;
            in.difficulty = difficulty_;
            in.renderDistance = renderDistance();
            in.mount = rideSimMob_;
            in.mountForward = (input.forward ? 1.0f : 0.0f) - (input.backward ? 1.0f : 0.0f);
            in.mountStrafe = (input.left ? 1.0f : 0.0f) - (input.right ? 1.0f : 0.0f);
            in.mountJump = horseFamily(kind) ? ridingJump_.tick(input.jump) : 0.0f;
            rideSim_->tick(in);
            vehicle->xo = vehicle->x, vehicle->yo = vehicle->y, vehicle->zo = vehicle->z, vehicle->yawO = vehicle->yaw;
            vehicle->x = m->x, vehicle->y = m->y, vehicle->z = m->z, vehicle->yaw = m->yaw;
            seatBody.onGround = m->onGround;
        } else if (boatEntity_ == id) {
            remote_->setControlledEntity(-1);
            boatEntity_ = -1;
            rideSim_.reset();
        }
        seatBody.x = vehicle->x;
        seatBody.y = vehicle->y;
        seatBody.z = vehicle->z;
        seatBody.yaw = vehicle->yaw;
    }
    if (steering) player_.yaw += boat_->deltaRotation, clampRiderYaw(boat_->yaw);  // (AbstractBoat.positionRider: the rider turns with the boat)
    sendRemoteTick(input, /*riding=*/true, steering ? &*boat_ : flying || walking ? &seatBody : nullptr);
    // The seat after the tick's step of the server's vehicles (tickPlayers, in sendRemoteTick): from before it, a minecart or a horse someone
    // else rides would be drawn a tick ahead of its rider.
    if (!steering) seatBody.x = vehicle->x, seatBody.y = vehicle->y, seatBody.z = vehicle->z, seatBody.yaw = vehicle->yaw;
    const std::array<double, 3> seat = isBoat ? seatBody.seat(isRaft, index, count) : remote_->seatOf(*vehicle, index, count);
    player_.x = seat[0];
    player_.y = seat[1];
    player_.z = seat[2];
    if (isBoat && !steering) clampRiderYaw(seatBody.yaw);
}

// What a mob of a server looks like beyond its kind, from its entity data (net::RemotePlayer.looks): what renderLocalMobs does for a world of one's own.
// ponytail: a creeper's swelling, a panda's games and a sniffer's digging are not shown
void GameSession::dressRemoteMob(MobPose& mob, const std::string& kind, const net::RemotePlayer& p) {
    const float partial = static_cast<float>(partialTick_);
    const auto bit = [&](int entry, int flag, int otherwise = 0) { return (p.look(entry, otherwise) & flag) != 0; };
    const auto pick = [](const auto& names, int i) { return std::string(names[i >= 0 && static_cast<std::size_t>(i) < std::size(names) ? i : 0]); };
    const auto shiver = [&] { mob.bodyYaw += static_cast<float>(std::cos(mob.ageTicks * 3.25) * 3.14159265358979 * 0.4); };  // (LivingEntityRenderer.isShaking)
    mob.sizeScale = net::remoteScale(kind, p);
    mob.baby = kind != "armor_stand" && net::remoteBaby(kind, p);
    if (kind == "armor_stand") mob.sizeScale = 1.0f;  // (a small one has a model of its own)
    mob.glowing = (p.entityFlags & 64) != 0;
    mob.saddle = !p.equipment[7].isEmpty();
    if (const ItemStack& body = p.equipment[6]; !body.isEmpty() && (!mob.baby || kind == "happy_ghast" || kind.ends_with("llama"))) {
        mob.body = body.type().name, mob.bodyTint = body.tintColor;
        if (kind == "wolf") mob.bodyCrack = wolfArmorCrack(body);
    }
    if (kind == "horse") {  // (Variant in the low byte, Markings in the next)
        static const char* const kCoats[] = {"white", "creamy", "chestnut", "brown", "black", "gray", "darkbrown"};
        static const char* const kMarks[] = {"", "white", "whitefield", "whitedots", "blackdots"};
        mob.texture = "horse/horse_" + pick(kCoats, p.look(19) & 0xFF);
        if (const std::string marks = pick(kMarks, p.look(19) >> 8 & 0xFF); !marks.empty()) mob.overlay = "horse/horse_markings_" + marks;
    } else if (kind.ends_with("llama")) {
        static const char* const kLlamas[] = {"creamy", "white", "brown", "gray"};
        mob.texture = "llama/llama_" + pick(kLlamas, p.look(21));
        mob.chested = bit(19, 1);
        if (mob.body.empty() && kind == "trader_llama") mob.body = "trader_llama_carpet";
    } else if (kind == "donkey" || kind == "mule") {
        mob.chested = bit(19, 1);
    } else if (kind == "sheep") {
        mob.woolColor = p.look(18) & 15;
        mob.sheared = bit(18, 16);
    } else if (kind == "bogged") {
        mob.sheared = bit(16, 1);
    } else if (kind == "snow_golem") {
        mob.sheared = !bit(16, 16, 16);  // (the pumpkin is on unless it is said not to be)
    } else if (kind == "creeper") {
        if (bit(17, 1)) mob.swirl = "creeper/creeper_armor";
    } else if (kind == "wither") {
        if (p.look(19) > 0) mob.texture = "wither/wither_invulnerable";
        if (p.health >= 0.0f && p.health <= 150.0f) mob.swirl = "wither/wither_armor";  // ponytail: half of the usual 300, whatever its max_health
    } else if (kind == "iron_golem") {
        const float left = p.health < 0.0f ? 1.0f : p.health / 100.0f;
        if (left < 0.75f) mob.overlay = std::string("iron_golem/iron_golem_crackiness_") + (left < 0.25f ? "high" : left < 0.5f ? "medium" : "low");
    } else if (kind == "shulker") {
        mob.attachFace = p.look(16);
        mob.peek = static_cast<float>(p.look(17)) * 0.01f;
    } else if (kind == "fox") {
        mob.foxSleeping = bit(19, 32);
        mob.sitting = bit(19, 1);
        mob.crouch = bit(19, 4) ? 3.0f : 0.0f;
        mob.pouncing = bit(19, 16);
        mob.texture = std::string(p.look(18) == 1 ? "fox/fox_snow" : "fox/fox") + (mob.foxSleeping ? "_sleep" : "");
    } else if (kind == "rabbit") {
        static const char* const kRabbits[] = {"brown", "white", "black", "white_splotched", "gold", "salt"};
        mob.texture = "rabbit/rabbit_" + (p.look(18) == 99 ? std::string("caerbannog") : pick(kRabbits, p.look(18)));
    } else if (kind == "parrot") {
        static const char* const kParrots[] = {"red_blue", "blue", "green", "yellow_blue", "grey"};
        mob.texture = "parrot/parrot_" + pick(kParrots, p.look(20));
        mob.sitting = bit(18, 1);
        mob.parrotPose = mob.sitting ? 2 : p.onGround ? 1 : 0;
    } else if (kind == "axolotl") {
        static const char* const kAxolotls[] = {"lucy", "wild", "gold", "cyan", "blue"};
        mob.texture = "axolotl/axolotl_" + pick(kAxolotls, p.look(18));
    } else if (kind == "mooshroom") {
        if (p.look(18) == 1) mob.texture = "cow/mooshroom_brown";
    } else if (kind == "frog") {
        if (const std::string v = remote_->registryName("frog_variant", p.look(18)); !v.empty()) mob.texture = "frog/frog_" + v;
    } else if (kind == "goat") {
        mob.horns = (p.look(19, 1) != 0 ? 1 : 0) | (p.look(20, 1) != 0 ? 2 : 0);
    } else if (kind == "bee") {
        mob.stung = bit(18, 4);
    } else if (kind == "strider") {
        if (p.look(19) != 0) mob.texture = "strider/strider_cold", shiver();
    } else if (kind == "panda") {
        static const char* const kGenes[] = {"normal", "lazy", "worried", "playful", "brown", "weak", "aggressive"};
        const std::string gene = pick(kGenes, p.look(21));
        const bool shown = (gene != "brown" && gene != "weak") || p.look(21) == p.look(22);  // (Gene.getVariantFromGenes: the recessive ones need both)
        if (shown && gene != "normal") mob.texture = "panda/panda_" + gene;
    } else if (kind == "vex") {
        if (bit(16, 1)) mob.charging = true, mob.texture = "illager/vex_charging";
    } else if (kind == "creaking") {
        mob.frozen = p.look(16, 1) == 0;
        mob.angry = p.look(17) != 0;
    } else if (kind == "enderman") {
        mob.holding = p.look(16) > 0;
        mob.angry = p.look(17) != 0;
    } else if (kind == "armadillo") {
        mob.inShell = p.look(18) == 2;
    } else if (kind == "turtle") {
        mob.hasEgg = p.look(18) != 0;
        mob.laying = p.look(19) != 0;
    } else if (kind == "copper_golem") {
        static const char* const kStages[] = {"", "_exposed", "_weathered", "_oxidized"};
        mob.texture = "copper_golem/copper_golem" + pick(kStages, p.look(16));
    } else if (kind == "warden") {
        // (its pose says what it does: roaring 11, sniffing 12, emerging 13, digging 14; a blow and a boom are events)
        const auto play = [&](const KeyframeAnimation& a, float ticks) { mob.animation = &a, mob.animationSeconds = (ticks + partial) / 20.0f; };
        const float in = static_cast<float>(p.poseTicks);
        if (p.pose == 11) play(kWardenRoar, in);
        else if (p.pose == 12) play(kWardenSniff, in);
        else if (p.pose == 13) play(kWardenEmerge, in);
        else if (p.pose == 14) play(kWardenDig, in);
        else if (p.motion.clip == MobClip::Attack) play(kWardenAttack, static_cast<float>(p.motion.age - p.motion.clipAge));
    } else if (kind == "villager" || kind == "zombie_villager") {  // VillagerProfessionLayer
        static const char* const kTypes[] = {"desert", "jungle", "plains", "savanna", "snow", "swamp", "taiga"};
        static const char* const kJobs[] = {"none", "armorer", "butcher", "cartographer", "cleric", "farmer", "fisherman", "fletcher", "leatherworker", "librarian", "mason", "nitwit", "shepherd", "toolsmith", "weaponsmith"};
        static const char* const kBadges[] = {"stone", "iron", "gold", "emerald", "diamond"};
        const std::string job = pick(kJobs, p.villager[1]);
        mob.layers.push_back(kind + "/type/" + pick(kTypes, p.villager[0] == net::RemotePlayer::kUntold ? 2 : p.villager[0]));
        if (!mob.baby && job != "none") {
            mob.layers.push_back(kind + "/profession/" + job);
            if (job != "nitwit") mob.layers.push_back(kind + "/profession_level/" + kBadges[std::clamp(p.villager[2], 1, 5) - 1]);
        }
        if (kind == "zombie_villager" && p.look(20) != 0) shiver();
    }
    if (kind == "pig" || kind == "cow" || kind == "chicken" || kind == "wolf" || kind == "cat") {  // (the variant's pictures)
        const bool tame = (kind == "wolf" || kind == "cat") && bit(18, 4);
        const std::string name = remote_->registryName(kind + "_variant", p.look(kind == "pig" ? 19 : kind == "wolf" ? 23 : kind == "cat" ? 20 : 18, net::RemotePlayer::kUntold));
        for (const MobVariant& v : mobVariants(kind)) {
            if (v.name == name) mob.texture = kind == "wolf" && tame && !v.tame.empty() ? v.tame : v.wild;
        }
        if (kind == "wolf" || kind == "cat") {
            mob.sitting = bit(18, 1);
            mob.collarColor = p.look(kind == "wolf" ? 21 : 23, 14);
            if (tame) mob.collar = kind == "wolf" ? "wolf/wolf_collar" : "cat/cat_collar";
            if (tame && kind == "wolf") {
                if (mob.texture.empty()) mob.texture = "wolf/wolf_tame";
                mob.tailAngle = (0.55f - (1.0f - (p.health < 0.0f ? 1.0f : std::clamp(p.health / 40.0f, 0.0f, 1.0f))) * 0.4f) * 3.14159265f;  // (Wolf.getTailAngle)
            }
        }
    }
    mob.swirlTime = static_cast<float>(mob.ageTicks);
}

// A server's mob, with what is a part of it but not of its model: a cart's block, an enderman's, a sulfur cube's, a fish's own model.
void GameSession::drawRemoteMob(MobPose& mob, const std::string& kind, const net::RemotePlayer& p, const std::array<double, 3>& camPos, int sky, int block, BodyHands* hands) {
    const Matrix4f viewProj = renderer_.viewProjection();
    const auto known = [this](int state) { return state > 0 && static_cast<std::size_t>(state) < registry_->stateCount(); };
    if (kind.ends_with("minecart")) {
        if (mob.bodyHidden) return;
        mobs_->render(viewProj, camPos, kind, mob);
        std::optional<Block> shown;
        if (known(p.cartBlock)) shown = static_cast<Block>(p.cartBlock);
        else if (kind == "furnace_minecart") {
            if (const auto furnace = registry_->find("furnace")) shown = registry_->with(registry_->with(*furnace, "facing", "north"), "lit", "false");  // ponytail: never lit
        } else if (kind == "chest_minecart" || kind == "hopper_minecart" || kind == "tnt_minecart") shown = registry_->find(kind.substr(0, kind.size() - 9));
        if (shown) hand_.renderCartBlock(renderer_, viewProj, camPos, *shown, mob.position, mob.bodyYaw, mob.headPitch, kind[0] == 'c' ? 8 : kind[0] == 'h' ? 1 : 6, -1.0, sky, block);
        return;
    }
    if (kind == "tropical_fish") {
        const int v = p.look(17);
        const bool large = (v & 0xFF) == 1;
        mob.tint = v >> 16 & 0xFF;
        mob.patternTint = v >> 24 & 0xFF;
        mob.pattern = std::string(large ? "fish/tropical_b_pattern_" : "fish/tropical_a_pattern_") + std::to_string(std::clamp(v >> 8 & 0xFF, 0, 5) + 1);
        return mobs_->render(viewProj, camPos, large ? "tropical_fish_large" : kind, mob);
    }
    if (kind == "pufferfish" && p.look(17) < 2) return mobs_->render(viewProj, camPos, p.look(17) == 0 ? "pufferfish_small" : "pufferfish_medium", mob);
    if (kind == "sulfur_cube") {
        if (const ItemStack& inside = p.equipment[6]; !inside.isEmpty() && inside.type().blockIndex >= 0) {
            if (!mob.bodyHidden) hand_.renderCubeBlock(renderer_, viewProj, camPos, registry_->defaultState(inside.type().blockIndex), mob.position, mob.bodyYaw, static_cast<double>(mob.sizeScale) * 0.5, -1.0, sky, block);
            mob.bodyHidden = true;
            mob.motion = nullptr;
        }
        return mobs_->render(viewProj, camPos, net::remoteSize(kind, p) == 1 ? "sulfur_cube_small" : kind, mob);
    }
    mobs_->render(viewProj, camPos, kind, mob, hands);
    if (kind == "enderman" && known(p.look(16)) && !mob.bodyHidden && !p.dying) hand_.renderCarriedBlock(renderer_, viewProj, camPos, static_cast<Block>(p.look(16)), mob.position, mob.bodyYaw, sky, block);
}

void GameSession::renderRemotePlayers(const std::array<double, 3>& camPos) {
    if (!remote_ || !body_) return;
    const float partial = static_cast<float>(partialTick_);
    const float t = static_cast<float>(partialTick_);
    const auto wrap = [](float degrees) {
        float d = std::fmod(degrees, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    const double maxDist = static_cast<double>(renderDistance()) * 16.0;
    const double maxDistSq = maxDist * maxDist;
    const Frustum frustum = extractFrustum(renderer_.viewProjection());
    for (const auto& [id, p] : remote_->players()) {
        const int cx = chunkOf(static_cast<int>(std::floor(p.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(p.z)));
        if (!renderer_.isChunkRendered(cx, cz)) continue;
        const double dx = p.x - camPos[0], dz = p.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        if (const std::string* type = remote_->isPlayerEntity(p) ? nullptr : remote_->mobName(p.type); type != nullptr) {  // (the Entity Distance option)
            float width = 0.0f, height = 0.0f;
            const double dy = p.y - camPos[1], reach = MobRenderer::sizeOf(*type, width, height) ? entityReach((static_cast<double>(width) * 2.0 + static_cast<double>(height)) / 3.0) : maxDist;
            if (dx * dx + dy * dy + dz * dz > reach * reach) continue;
        }
        {  // (EntityRenderer.shouldRender: who is out of the view is left out. ponytail: generous boxes, the types' own sizes are not at hand)
            const bool player = remote_->isPlayerEntity(p);
            const std::string* type = player ? nullptr : remote_->mobName(p.type);
            const float half = player ? 1.5f : type != nullptr && *type == "ender_dragon" ? 20.0f : 4.0f, up = player ? 3.0f : half * 1.5f;
            const float px = static_cast<float>(dx + (p.xo - p.x) * (1.0 - partialTick_)), py = static_cast<float>(p.yo + (p.y - p.yo) * partialTick_ - camPos[1]),
                        pz = static_cast<float>(dz + (p.zo - p.z) * (1.0 - partialTick_));
            if (!frustum.mayContain({px - half, py - half, pz - half}, {px + half, py + up, pz + half})) continue;
        }
        if (!remote_->isPlayerEntity(p)) {  // a mob: its model and picture by its type
            const std::string* type = remote_->mobName(p.type);
            if (type == nullptr || !mobs_) continue;
            if (thrownItems_.count(p.type) != 0 || *type == "ominous_item_spawner") continue;  // (drawn as an item: see pumpRemote, renderShownItems)
            if (*type == "item_frame" || *type == "glow_item_frame") {  // a frame with what is in it
                const std::array<double, 3> middle = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
                const float facing = p.data == 2 ? 180.0f : p.data == 3 ? 0.0f : p.data == 4 ? 90.0f : p.data == 5 ? 270.0f : p.data <= 1 ? 0.0f : p.yaw;
                const float pitch = p.data == 1 ? -90.0f : p.data == 0 ? 90.0f : 0.0f;  // (the add packet's direction: down 0, up 1)
                // A map is its picture on the frame; any other item is drawn as its own model (as the singleplayer frames do), the frame holds no picture.
                const bool glow = *type == "glow_item_frame", map = session::mapIdOf(p.stack) >= 0;
                const Texture2D* icon = nullptr;
                if (map) icon = mapTexture(p.stack, true);
                int frameSky = 15, frameBlock = 0;
                renderer_.lightAtWithCarried(static_cast<int>(std::floor(middle[0])), static_cast<int>(std::floor(middle[1])), static_cast<int>(std::floor(middle[2])), frameSky, frameBlock);
                mobs_->renderItemFrame(renderer_.viewProjection(), camPos, glow, middle, facing, icon, p.frameRotation,
                                       glow ? std::array<float, 3>{1.0f, 1.0f, 1.0f} : entityLightColor(frameSky, frameBlock, static_cast<float>(services_.options.gamma)), 0.25, pitch);
                if (!map && !p.stack.isEmpty()) renderFramedItem(camPos, p.stack, middle, facing, pitch, p.frameRotation, glow ? 15 : frameSky, glow ? 15 : frameBlock, p.entityId);
                continue;
            }
            if (*type == "painting") {  // a picture on a square, facing the way the game says (the direction in the add packet: north 2, south 3, west 4, east 5)
                const net::PaintingVariantInfo* variant = remote_->paintingVariant(p.variant);
                if (variant == nullptr) continue;
                std::string asset = variant->asset;
                if (asset.compare(0, 10, "minecraft:") == 0) asset.erase(0, 10);
                const std::array<double, 3> middle = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
                const float facing = p.data == 2 ? 180.0f : p.data == 3 ? 0.0f : p.data == 4 ? 90.0f : p.data == 5 ? 270.0f : p.yaw;
                int paintingSky = 15, paintingBlock = 0;
                renderer_.lightAtWithCarried(static_cast<int>(std::floor(middle[0])), static_cast<int>(std::floor(middle[1])), static_cast<int>(std::floor(middle[2])), paintingSky, paintingBlock);
                mobs_->renderPainting(renderer_.viewProjection(), camPos, asset, variant->width, variant->height, middle, facing,
                                      entityLightColor(paintingSky, paintingBlock, static_cast<float>(services_.options.gamma)));
                continue;
            }
            // An invisible one that wears and holds nothing leaves nothing to see (a lobby is full of such stands: they hold up the writing).
            if (*type == "armor_stand" && (p.entityFlags & (32 | 64)) == 32 && std::all_of(p.equipment.begin(), p.equipment.end(), [](const ItemStack& s) { return s.isEmpty(); })) continue;
            MobPose mob;
            mob.position = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
            const float mobYaw = p.yawO + wrap(p.yaw - p.yawO) * partial;
            mob.bodyYaw = mobYaw;
            mob.headYaw = wrap((p.headYawO + wrap(p.headYaw - p.headYawO) * partial) - mobYaw);
            mob.headPitch = p.pitchO + (p.pitch - p.pitchO) * partial;
            mob.walkPosition = p.walkPosition - p.walkSpeed * (1.0f - partial);
            mob.walkSpeed = std::min(1.0f, p.walkSpeedO + (p.walkSpeed - p.walkSpeedO) * partial);
            mob.motion = &p.motion;
            mob.partial = partial;
            mob.id = p.entityId;
            mob.onGround = p.onGround;
            mob.inWater = registry_->state(renderer_.level().block(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y + 0.1)), static_cast<int>(std::floor(p.z)))).has(kStateWater);
            mob.moving = p.deltaX * p.deltaX + p.deltaZ * p.deltaZ > 1.0e-7;
            mob.resting = p.deltaX == 0.0 && p.deltaY == 0.0 && p.deltaZ == 0.0;  // (a bat that hangs is the only one that keeps still)
            mob.ageTicks = static_cast<double>(p.motion.age) + partialTick_;
            if (p.motion.clip == MobClip::Attack) mob.attack = std::max(0.0f, static_cast<float>(p.motion.clipEnd - p.motion.age) - partial);
            mob.standFlags = p.standFlags;
            mob.riding = p.vehicle >= 0;
            mob.standPose = p.standPose;
            int mobSky = 15, mobBlock = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(mob.position[0])), static_cast<int>(std::floor(mob.position[1] + 1.0)), static_cast<int>(std::floor(mob.position[2])), mobSky, mobBlock);
            mob.light = entityLightColor(mobSky, shinesInTheDark(*type) ? 15 : mobBlock, static_cast<float>(services_.options.gamma));
            // The red of a hit and the fall of a death (LivingEntityRenderer: hasRedOverlay, setupRotations), the flames, and who is invisible.
            mob.hurt = p.hurtTime > 0 || p.dying ? 1.0f : 0.0f;
            mob.death = p.dying ? static_cast<float>(p.deathTime) + partial + 1.0f : 0.0f;
            mob.bodyHidden = (p.entityFlags & 32) != 0;
            if (*type == "leash_knot") mob.position[1] -= 1.501;  // (the mob drawing lifts models by it)
            for (std::size_t i = 0; i < 4; ++i) {  // what it wears and holds
                const ItemStack& worn = p.equipment[5 - i];
                if (!worn.isEmpty() && worn.type().armorSlot != EquipSlot::None) mob.armor[i] = worn.type().name, mob.armorFoil[i] = hasFoil(worn), mob.armorTrim[i] = armorTrim(worn), mob.armorTint[i] = worn.tintColor;
                else if (i == 1 && !worn.isEmpty() && worn.type().name == "elytra") mob.armor[i] = "elytra";
            }
            dressRemoteMob(mob, *type, p);
            BodyHands hands;
            drawRemoteMob(mob, *type, p, camPos, mobSky, mobBlock, &hands);
            if (hands.valid) {
                hand_.renderItemInHand(renderer_, renderer_.viewProjection(), p.equipment[0], hands.right, false, mobSky, mobBlock);
                hand_.renderItemInHand(renderer_, renderer_.viewProjection(), p.equipment[1], hands.left, true, mobSky, mobBlock);
                drawWornHead(p.equipment[5], hands, mobSky, mobBlock);
            }
            continue;
        }
        // Who is not seen: the invisible (the flag of entity data 0) and, unless this player is one too, spectators.
        if ((p.entityFlags & 32) != 0) continue;
        if (const net::TabEntry* listed = remote_->tabEntry(p.id); listed != nullptr && listed->gameMode == 3 && info_.gameType != 3) continue;
        BodyPose pose;
        pose.position = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
        const float headYaw = p.headYawO + wrap(p.headYaw - p.headYawO) * t;
        const float lookPitch = p.pitchO + (p.pitch - p.pitchO) * t;
        const float lookYaw = p.yawO + wrap(p.yaw - p.yawO) * t;
        float bodyYaw = p.bodyYawO + wrap(p.bodyYaw - p.bodyYawO) * t;  // (the body follows the walk; the head turns on it)
        const net::RemotePlayer* mount = p.vehicle >= 0 ? [&]() -> const net::RemotePlayer* {
            const auto it = remote_->players().find(p.vehicle);
            return it == remote_->players().end() ? nullptr : &it->second;
        }() : nullptr;
        pose.riding = mount != nullptr;
        if (mount != nullptr) {  // LivingEntityRenderer: on a mount the body goes where the mount does (a boat or a minecart turns it altogether, a living mount holds it within 85 degrees of the head)
            const float mountYaw = mount->yawO + wrap(mount->yaw - mount->yawO) * t;
            const std::string* mountType = remote_->mobName(mount->type);
            const bool vehicle = mountType != nullptr && (mountType->find("boat") != std::string::npos || mountType->find("raft") != std::string::npos || mountType->find("minecart") != std::string::npos);
            if (vehicle) {
                bodyYaw = mountYaw;
            } else {
                float diff = std::clamp(wrap(headYaw - mountYaw), -85.0f, 85.0f);
                bodyYaw = headYaw - diff;
                if (std::abs(diff) > 50.0f) bodyYaw += diff * 0.2f;
            }
        }
        pose.bodyYaw = bodyYaw;
        pose.headYaw = wrap(headYaw - bodyYaw);
        pose.headPitch = lookPitch;
        pose.walkPosition = p.walkPosition - p.walkSpeed * (1.0f - t);
        pose.walkSpeed = pose.riding ? 0.0f : std::min(1.0f, p.walkSpeedO + (p.walkSpeed - p.walkSpeedO) * t);
        {  // LivingEntity.getAttackAnim: the swing between two ticks (a swing that has just started over again wraps)
            float step = p.swing - p.swingO;
            if (step < 0.0f) step += 1.0f;
            pose.attackProgress = p.swing == 0.0f && p.swingO == 0.0f ? 0.0f : p.swingO + step * t;
        }
        pose.leftHanded = p.mainArmLeft;
        pose.swingOffHand = p.swingOffHand;
        pose.crouching = p.sneaking && !pose.riding;
        if (p.pose == 2) {  // sleeping: the bed's direction (Entity.getBedOrientation: the bed block's facing, from the block at the sleeping position) decides how it lies
            pose.sleeping = true;
            pose.crouching = false;
            pose.sleepYaw = bodyYaw;
            if (p.hasSleepPos) {
                const Block bedBlock = renderer_.level().block(p.sleepX, p.sleepY, p.sleepZ);
                if (registry_->type(bedBlock).name.find("_bed") != std::string::npos) {
                    if (const auto bed = bedFacing(registry_->get(bedBlock, "facing"))) {
                        pose.sleepYaw = bed->bodyTurn;
                        pose.hasBed = true;
                        pose.bedStepX = bed->dx;
                        pose.bedStepZ = bed->dz;
                    }
                }
            }
        }
        pose.skin = net::defaultSkinOf(p.id);
        const net::SkinInfo* ownSkin = remote_->skinOf(p.id);
        if (ownSkin != nullptr) {  // a skin of their own, once it has come
            if (const auto texture = skinTextures_.find(ownSkin->hash); texture != skinTextures_.end()) {
                pose.customSkin = texture->second.get();
                pose.customSlim = ownSkin->slim;
            } else {
                remote_->wantSkin(p.id);
            }
        }
        pose.cape = capeFor(ownSkin != nullptr ? ownSkin->capeHash : std::string());
        for (std::size_t part = 0; part < pose.parts.size(); ++part) pose.parts[part] = (p.skinParts >> part & 1) != 0;  // the Skin Customization they chose
        pose.ageTicks = playerAgeTicks_ + partialTick_;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 1.0)), static_cast<int>(std::floor(pose.position[2])), sky, block);
        pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
        for (std::size_t i = 0; i < 4; ++i) {  // head, chest, legs, feet: the equipment slots 5, 4, 3 and 2
            const ItemStack& worn = p.equipment[5 - i];
            if (!worn.isEmpty() && worn.type().armorSlot != EquipSlot::None) pose.armor[i] = worn.type().name, pose.armorFoil[i] = hasFoil(worn), pose.armorTrim[i] = armorTrim(worn), pose.armorTint[i] = worn.tintColor;
        }
        pose.elytra = !p.equipment[4].isEmpty() && p.equipment[4].type().name == "elytra";
        pose.elytraX = p.elytraXO + (p.elytraX - p.elytraXO) * t;
        pose.elytraY = p.elytraYO + (p.elytraY - p.elytraYO) * t;
        pose.elytraZ = p.elytraZO + (p.elytraZ - p.elytraZO) * t;
        // Swimming (Player.getSwimAmount) and what the game needs for it: whether the water is round them (the body then follows the view's pitch)
        pose.swimAmount = p.swimAmountO + (p.swimAmount - p.swimAmountO) * t;
        pose.visuallySwimming = p.pose == 3;
        {
            const BlockRegistry& registry = blockRegistry();
            const Block at = renderer_.level().block(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 0.4)), static_cast<int>(std::floor(pose.position[2])));
            pose.inWater = registry.state(at).has(kStateWater);
        }
        // Gliding (AvatarRenderer.setupRotations): the body leans over as it picks up speed, and turns toward where it is going when that is not where it looks
        if ((p.entityFlags & 0x80) != 0) {
            const double deltaX = p.deltaXO + (p.deltaX - p.deltaXO) * partialTick_, deltaY = p.deltaYO + (p.deltaY - p.deltaYO) * partialTick_, deltaZ = p.deltaZO + (p.deltaZ - p.deltaZO) * partialTick_;
            poseGliding(pose, static_cast<float>(p.fallFlyingTicks) + t, lookYaw, lookPitch, deltaX, deltaY, deltaZ);
        }
        if (pose.cape != nullptr) {  // how the cape hangs and swings (AvatarRenderer.extractCapeState); it lies flat along the body in a glide
            const float flown = static_cast<float>(p.fallFlyingTicks) + t;
            const float glide = (p.entityFlags & 0x80) != 0 ? std::clamp(flown * flown / 100.0f, 0.0f, 1.0f) : 0.0f;
            const CapeAngles angles = capeAngles(p.cloak, t, p.xo, p.x, p.yo, p.y, p.zo, p.z, p.bodyYawO, p.bodyYaw, glide);
            pose.capeFlap = angles.flap;
            pose.capeLean = angles.lean;
            pose.capeLean2 = angles.lean2;
        }
        pose.hurt = p.hurtTime > 0 || p.deathTime > 0 ? 1.0f : 0.0f;
        if (p.deathTime > 0) {
            const float fallen = std::sqrt(std::max(0.0f, (static_cast<float>(p.deathTime) + t - 1.0f) / 20.0f * 1.6f));
            pose.deathAngle = std::min(fallen, 1.0f) * 90.0f;
        }
        // The arms (AvatarRenderer.getArmPose): an item in the hand is held forward, a shield blocks, a bow is drawn, a spyglass is held to the eye ... when it is being used
        const bool using_ = (p.livingFlags & 1) != 0;
        const bool usingOffHand = (p.livingFlags & 2) != 0;
        const auto armPoseOf = [&](const ItemStack& stack, bool beingUsed) {
            if (stack.isEmpty()) return ArmPose::Empty;
            if (!p.swinging && stack.charged && stack.type().name == "crossbow") return ArmPose::CrossbowHold;  // a loaded crossbow is held up
            if (beingUsed) {
                const std::string& name = stack.type().name;
                if (name == "crossbow") return ArmPose::CrossbowCharge;
                if (name == "shield") return ArmPose::Block;
                if (name == "bow") return ArmPose::BowAndArrow;
                if (name == "trident" || (name.size() > 6 && name.compare(name.size() - 6, 6, "_spear") == 0)) return ArmPose::ThrowTrident;
                if (name == "spyglass") return ArmPose::Spyglass;
                if (name == "goat_horn") return ArmPose::TootHorn;
                if (name == "brush") return ArmPose::Brush;
            }
            return ArmPose::Item;
        };
        const ArmPose mainPose = armPoseOf(p.equipment[0], using_ && !usingOffHand), offPose = armPoseOf(p.equipment[1], using_ && usingOffHand);
        pose.crossbowTicks = static_cast<float>(p.usingTicks) + t;
        pose.rightArmPose = p.mainArmLeft ? offPose : mainPose;
        pose.leftArmPose = p.mainArmLeft ? mainPose : offPose;
        BodyHands hands;
        body_->render(renderer_.viewProjection(), camPos, pose, &hands);
        if (hands.valid) {  // what is held: the main hand's item in the main arm, the other in the other
            hand_.renderItemInHand(renderer_, renderer_.viewProjection(), p.equipment[0], p.mainArmLeft ? hands.left : hands.right, p.mainArmLeft, sky, block);
            hand_.renderItemInHand(renderer_, renderer_.viewProjection(), p.equipment[1], p.mainArmLeft ? hands.right : hands.left, !p.mainArmLeft, sky, block);
        }
        drawWornHead(p.equipment[5], hands, sky, block);
    }
}

// EntityRenderer.renderNameTag: the name hangs half a block over the head, always the same size in the world (a quarter of a pixel... 0.025 of a block for every pixel of
// the font), on a box of the background colour. It is not shown beyond 64 blocks or when the team hides it. Here (singleplayer) a named mob's
// name is shown so while the crosshair is on it, or always with CustomNameVisible (Mob.shouldShowName), dressed in its team's colours, and
// hidden as its team's nametagVisibility says (never, or hideForOtherTeams / hideForOwnTeam against the player's team).
void GameSession::drawNameTags(GuiGraphics& g, int guiWidth, int guiHeight, const Camera& cam) {
    const Matrix4f& m = joined_ ? tagView_ : renderer_.viewProjection();
    const auto project = [&](double wx, double wy, double wz, float& sx, float& sy, float& w) {
        const float x = static_cast<float>(wx - cam.x), y = static_cast<float>(wy - cam.y), z = static_cast<float>(wz - cam.z);
        const float cx = m.m[0] * x + m.m[4] * y + m.m[8] * z + m.m[12], cy = m.m[1] * x + m.m[5] * y + m.m[9] * z + m.m[13];
        w = m.m[3] * x + m.m[7] * y + m.m[11] * z + m.m[15];
        if (w <= 0.05f) return false;
        sx = (cx / w * 0.5f + 0.5f) * static_cast<float>(guiWidth);
        sy = (1.0f - (cy / w * 0.5f + 0.5f)) * static_cast<float>(guiHeight);
        return true;
    };
    const auto tag = [&](const std::string& text, double px, double top, double pz) {
        float sx, sy, w, rx, ry, rw;
        if (!project(px, top, pz, sx, sy, w)) return;
        const double yawRad = static_cast<double>(cam.look.yaw) * 0.017453292519943295;
        if (!project(px - std::cos(yawRad) * 0.025, top, pz - std::sin(yawRad) * 0.025, rx, ry, rw)) return;
        const float scale = std::abs(rx - sx);
        if (scale < 0.05f) return;
        const StyledText styled = parseLegacyFormatting(text);  // (a team's colours are section codes)
        const int width = styledWidth(g, styled);
        g.pushPose();
        g.pose().translate(sx, sy).scale(scale);
        g.fill(-width / 2 - 1, -1, width / 2 + 1, 9, 0x40000000u);
        drawStyled(g, styled, static_cast<float>(-width / 2), 0.0f, 0xFFFFFF, false);
        g.popPose();
    };
    if (const Player* p = otherPlayer(); p != nullptr && !p->sneaking && !p->spectator) {
        const auto at = p->position(partialTick_);
        if (std::hypot(at[0] - cam.x, at[1] - cam.y, at[2] - cam.z) < 64.0) tag(seat_ == 0 ? kSecondName : services_.playerName, at[0], at[1] + p->eyeHeight() + 0.7, at[2]);
    }
    if (!remote_) {
        if (!mobSim_) return;
        const auto look = aimLook().forward();
        const int aimed = mobSim_->pick(player_.eyePosition(partialTick_), look, std::min(3.0, target_ ? target_->distance : 3.0));
        const Team* mine = scoreboard_.teamOf(services_.playerName);
        for (const Mob& mob : mobSim_->mobs()) {
            if (mob.customName.empty() || mob.dead() || (!mob.customNameVisible && mob.id != aimed)) continue;
            const std::string holder = mobScoreHolder(mob);
            if (const Team* team = scoreboard_.teamOf(holder)) {
                const std::string& rule = team->nametagVisibility;
                if (rule == "never" || (rule == "hideForOtherTeams" && team != mine) || (rule == "hideForOwnTeam" && team == mine)) continue;
            }
            const double px = mob.xo + (mob.x - mob.xo) * partialTick_, py = mob.yo + (mob.y - mob.yo) * partialTick_, pz = mob.zo + (mob.z - mob.zo) * partialTick_;
            const double dx = px - cam.x, dy = py - cam.y, dz = pz - cam.z;
            if (dx * dx + dy * dy + dz * dz > 64.0 * 64.0) continue;
            tag(scoreboard_.formatName(holder, mob.customName), px, py + mob.height + 0.5, pz);
        }
        return;
    }
    // The nearest first, so many of them at most, and drawn from the far end (a crowd and a lobby's hundred lines of writing: every one is a line of text a frame).
    struct Named {
        double distanceSq, x, top, z;
        const net::RemotePlayer* who;
    };
    static std::vector<Named> named;  // (kept, not made anew each frame)
    named.clear();
    for (const auto& [id, p] : remote_->players()) {
        const bool player = remote_->isPlayerEntity(p);
        if (player ? (p.entityFlags & 32) != 0 || !remote_->nameTagVisible(p.id) : !p.nameShown || p.customName.empty()) continue;
        const double px = p.xo + (p.x - p.xo) * partialTick_, py = p.yo + (p.y - p.yo) * partialTick_, pz = p.zo + (p.z - p.zo) * partialTick_;
        const double dx = px - cam.x, dy = py - cam.y, dz = pz - cam.z, distanceSq = dx * dx + dy * dy + dz * dz;
        if (distanceSq > 64.0 * 64.0) continue;
        double height = player ? (p.sneaking ? 1.5 : 1.8) : (p.standFlags & 16) != 0 ? 0.0 : (p.standFlags & 1) != 0 ? 0.9875 : 1.975;  // (an armor stand's)
        if (Aabb box{}; !player && remote_->mobName(p.type) != nullptr && *remote_->mobName(p.type) != "armor_stand" && remoteBox(p, box)) height = box.maxY - box.minY;
        float sx, sy, w;
        if (!project(px, py + height + 0.5, pz, sx, sy, w) || sx < -100.0f || sx > static_cast<float>(guiWidth) + 100.0f || sy < -20.0f || sy > static_cast<float>(guiHeight) + 20.0f) continue;
        named.push_back({distanceSq, px, py + height + 0.5, pz, &p});
    }
    const std::size_t most = std::min<std::size_t>(named.size(), lowMemory() ? 32 : 200);
    std::partial_sort(named.begin(), named.begin() + static_cast<std::ptrdiff_t>(most), named.end(), [](const Named& a, const Named& b) { return a.distanceSq < b.distanceSq; });
    for (std::size_t i = most; i-- > 0;) {
        const Named& n = named[i];
        const StyledText name = remote_->isPlayerEntity(*n.who) ? remote_->decoratedName(n.who->id) : n.who->customName;
        if (name.empty()) continue;
        float sx, sy, w, rx, ry, rw;
        if (!project(n.x, n.top, n.z, sx, sy, w)) continue;
        // How many GUI pixels one pixel of the font is: 0.025 of a block at this distance.
        const double yawRad = static_cast<double>(cam.look.yaw) * 0.017453292519943295;
        if (!project(n.x - std::cos(yawRad) * 0.025, n.top, n.z - std::sin(yawRad) * 0.025, rx, ry, rw)) continue;
        const float scale = std::abs(rx - sx);
        if (scale < 0.05f) continue;
        const int width = styledWidth(g, name);
        g.pushPose();
        g.pose().translate(sx, sy).scale(scale);
        g.fill(-width / 2 - 1, -1, width / 2 + 1, 9, 0x40000000u);
        drawStyled(g, name, static_cast<float>(-width / 2), 0.0f, 0xFFFFFF, false);
        g.popPose();
    }
}

// PlayerTabOverlay.extractRenderState, shown while the player list key is held: the header, then the players (the first 80, in the order of the game's comparator) in columns of
// up to twenty, each with the head from their own skin (when the connection is encrypted, as the game does), the name (italic for a spectator, dimmed) and the ping bars, then the footer.
// The score column of a list objective (hearts, numbers) is not drawn: the scoreboard is not followed.
// (FALCON_TEST_TAB=1: shows the list with made-up players, with no server, for a look at the layout; a test aid.)
void GameSession::drawPlayerList(GuiGraphics& g, int guiWidth) {
    static const bool testTab = std::getenv("FALCON_TEST_TAB") != nullptr;
    if (!testTab && (!remote_ || !isDown("key.playerlist"))) return;
    std::vector<net::TabEntry> list;
    StyledText header, footer;
    bool showHeads = true;
    if (remote_ != nullptr) {
        list = remote_->tabList(80);
        header = remote_->tabHeader();
        footer = remote_->tabFooter();
        showHeads = remote_->encrypted();
    } else {
        static const char* const kNames[] = {"Steve_the_Builder", "Alex", "xX_Miner_Xx", "Notch", "jeb_", "Dinnerbone", "Herobrine", "CreeperSlayer", "Zuri", "kai"};
        for (int i = 0; i < 45; ++i) {
            net::TabEntry e;
            e.id[0] = static_cast<std::uint8_t>(i * 37 + 5);
            e.id[7] = static_cast<std::uint8_t>(i);
            e.name = std::string(kNames[i % 10]) + (i >= 10 ? std::to_string(i) : std::string());
            e.gameMode = i % 11 == 10 ? 3 : 0;
            e.latency = i == 4 ? -1 : (i * 53) % 1200;
            list.push_back(e);
        }
        header = {TextSpan{"Firecrest test server", 0xFFAA00, true}, TextSpan{"\n"}, TextSpan{"play.example.net", 0x55FFFF, true}};
        footer = {TextSpan{"A footer line that is long enough to need wrapping when the window is narrow, with a second part", 0xAAAAAA, true}};
    }
    std::vector<StyledText> names;
    names.reserve(list.size());
    int maxNameWidth = g.textWidth(" ");
    for (const net::TabEntry& e : list) {
        StyledText name = remote_ != nullptr ? remote_->decoratedName(e.id) : StyledText{TextSpan{e.name}};
        if (e.gameMode == 3) {
            for (TextSpan& span : name) span.italic = true;  // (PlayerTabOverlay.decorateName)
        }
        maxNameWidth = std::max(maxNameWidth, styledWidth(g, name));
        names.push_back(std::move(name));
    }
    const int playerCount = static_cast<int>(list.size());
    int rows = playerCount, columns = 1;
    while (rows > 20) {
        ++columns;
        rows = (playerCount + columns - 1) / columns;
    }
    columns = std::max(columns, 1);
    const int columnWidth = std::min(columns * ((showHeads ? 9 : 0) + maxNameWidth + 13), guiWidth - 50) / columns;
    const int left = guiWidth / 2 - (columnWidth * columns + (columns - 1) * 5) / 2;
    int totalWidth = columnWidth * columns + (columns - 1) * 5;
    std::vector<StyledText> headerLines, footerLines;
    if (!header.empty()) headerLines = wrapStyledText(g.font(), header, guiWidth - 50, 1000);
    if (!footer.empty()) footerLines = wrapStyledText(g.font(), footer, guiWidth - 50, 1000);
    for (const StyledText& line : headerLines) totalWidth = std::max(totalWidth, styledWidth(g, line));
    for (const StyledText& line : footerLines) totalWidth = std::max(totalWidth, styledWidth(g, line));
    constexpr std::uint32_t kPanel = 0x80000000u;  // Integer.MIN_VALUE
    int y = 10;
    if (!headerLines.empty()) {
        g.fill(guiWidth / 2 - totalWidth / 2 - 1, y - 1, guiWidth / 2 + totalWidth / 2 + 1, y + static_cast<int>(headerLines.size()) * 9, kPanel);
        for (const StyledText& line : headerLines) {
            drawStyled(g, line, static_cast<float>(guiWidth / 2 - styledWidth(g, line) / 2), static_cast<float>(y), 0xFFFFFF, true);
            y += 9;
        }
        ++y;
    }
    g.fill(guiWidth / 2 - totalWidth / 2 - 1, y - 1, guiWidth / 2 + totalWidth / 2 + 1, y + rows * 9, kPanel);
    static constexpr const char* kDefaultSkins[9] = {"alex", "ari", "efe", "kai", "makena", "noor", "steve", "sunny", "zuri"};
    for (int i = 0; i < playerCount; ++i) {
        const net::TabEntry& e = list[static_cast<std::size_t>(i)];
        const int column = i / rows, row = i % rows;
        int x = left + column * columnWidth + column * 5;
        const int ey = y + row * 9;
        g.fill(x, ey, x + columnWidth, ey + 8, 0x20FFFFFFu);
        const int columnLeft = x;
        if (showHeads) {  // PlayerFaceRenderer.draw: the face, then the hat layer over it
            const Texture2D* skin = nullptr;
            if (const net::SkinInfo* own = remote_ != nullptr ? remote_->skinOf(e.id) : nullptr) {
                if (const auto texture = skinTextures_.find(own->hash); texture != skinTextures_.end()) skin = texture->second.get();
                else remote_->wantSkin(e.id);
            }
            if (skin == nullptr) {
                const int index = net::defaultSkinOf(e.id);
                skin = &g.textures().get(std::string("entity/player/") + (index < 9 ? "slim/" : "wide/") + kDefaultSkins[index % 9] + ".png");
            }
            g.blit(*skin, x, ey, 8.0f, 8.0f, 8, 8, 64, 64);
            if (e.hat) g.blit(*skin, x, ey, 40.0f, 8.0f, 8, 8, 64, 64);
            x += 9;
        }
        const std::uint32_t alpha = e.gameMode == 3 ? 0x91000000u : 0xFF000000u;  // (a spectator's name is dimmed: -1862270977)
        drawStyled(g, names[static_cast<std::size_t>(i)], static_cast<float>(x), static_cast<float>(ey), 0xFFFFFF, true, alpha);
        const char* ping = e.latency < 0 ? "icon/ping_unknown" : e.latency < 150 ? "icon/ping_5" : e.latency < 300 ? "icon/ping_4" : e.latency < 600 ? "icon/ping_3" : e.latency < 1000 ? "icon/ping_2" : "icon/ping_1";
        g.blitSprite(ping, columnLeft + columnWidth - 11, ey, 10, 8);
    }
    if (!footerLines.empty()) {
        y += rows * 9 + 1;
        g.fill(guiWidth / 2 - totalWidth / 2 - 1, y - 1, guiWidth / 2 + totalWidth / 2 + 1, y + static_cast<int>(footerLines.size()) * 9, kPanel);
        for (const StyledText& line : footerLines) {
            drawStyled(g, line, static_cast<float>(guiWidth / 2 - styledWidth(g, line) / 2), static_cast<float>(y), 0xFFFFFF, true);
            y += 9;
        }
    }
}

}  // namespace falcon
