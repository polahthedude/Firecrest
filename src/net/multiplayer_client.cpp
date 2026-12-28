#include "falcon/net/multiplayer_client.hpp"
#include "falcon/net/sign_in.hpp"
#include "falcon/world/boat.hpp"
#include "falcon/util/log.hpp"

#include "falcon/net/crypto.hpp"
#include "falcon/net/packet_ids.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace falcon::net {

namespace {

// Falcon's Face order (east, west, up, down, south, north) to the protocol's Direction order (down, up, north, south, west, east).
constexpr int kProtocolDirection[6] = {5, 4, 1, 0, 3, 2};

std::int64_t packBlockPos(int x, int y, int z) {
    return (static_cast<std::int64_t>(x & 0x3FFFFFF) << 38) | (static_cast<std::int64_t>(z & 0x3FFFFFF) << 12) | static_cast<std::int64_t>(y & 0xFFF);
}

void unpackBlockPos(std::int64_t v, int& x, int& y, int& z) {
    x = static_cast<int>(v >> 38);
    y = static_cast<int>(v << 52 >> 52);
    z = static_cast<int>(v << 26 >> 38);
}

float angleOf(int byteValue) { return static_cast<float>(byteValue) * 360.0f / 256.0f; }

std::uint32_t formattingColor(int index) {
    static constexpr std::uint32_t kColors[16] = {0x000000, 0x0000AA, 0x00AA00, 0x00AAAA, 0xAA0000, 0xAA00AA, 0xFFAA00, 0xAAAAAA,
                                                  0x555555, 0x5555FF, 0x55FF55, 0x55FFFF, 0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF};
    return kColors[index & 15];
}

struct PositionMoveRotation {
    double x = 0, y = 0, z = 0, dx = 0, dy = 0, dz = 0;
    float yaw = 0, pitch = 0;
};

PositionMoveRotation readPositionMoveRotation(Reader& r) {
    PositionMoveRotation p;
    p.x = r.f64();
    p.y = r.f64();
    p.z = r.f64();
    p.dx = r.f64();
    p.dy = r.f64();
    p.dz = r.f64();
    p.yaw = r.f32();
    p.pitch = r.f32();
    return p;
}

// The delta of move_entity_pos(_rot) (VecDelta): a varint with on-ground in bit 0 and the number of steps above it; with no steps one delta of three shorts, else whether to
// start on them at once and each step (its ticks, three shorts), relative to the one before. In blocks, summed; a plain delta is one step of three ticks (the update interval of a mob).
struct MoveDelta {
    double dx = 0, dy = 0, dz = 0;
    bool onGround = false, atOnce = false;
    std::vector<MoveStep> steps;  // where each step ends, from (0, 0, 0)
};

MoveDelta readMoveDelta(Reader& r) {
    MoveDelta d;
    const int packed = r.varint();
    d.onGround = (packed & 1) != 0;
    const int steps = static_cast<int>(static_cast<std::uint32_t>(packed) >> 1);
    if (steps > 0) d.atOnce = r.boolean();
    for (int i = 0; i < std::max(1, steps) && r.ok && i < 256; ++i) {
        MoveStep s;
        if (steps > 0) s.ticks = std::clamp(r.varint(), 0, 1000);
        s.x = d.dx += r.i16() / 4096.0;
        s.y = d.dy += r.i16() / 4096.0;
        s.z = d.dz += r.i16() / 4096.0;
        d.steps.push_back(s);
    }
    return d;
}

// PositionPath (entity_position_sync): a varint kind, 0 one position (three doubles), 1 a list of steps (each a position and its ticks)
// and whether to start on them at once.
std::vector<MoveStep> readPositionPath(Reader& r, bool& atOnce) {
    std::vector<MoveStep> path;
    const int kind = r.varint();
    const int n = kind == 0 ? 1 : r.varint();
    for (int i = 0; i < n && r.ok && i < 256; ++i) {
        MoveStep s;
        s.x = r.f64();
        s.y = r.f64();
        s.z = r.f64();
        if (kind != 0) s.ticks = std::clamp(r.varint(), 0, 1000);
        path.push_back(s);
    }
    atOnce = kind != 0 && r.boolean();
    if (path.empty()) r.ok = false;
    return path;
}

// Sends an entity along steps to (e.syaw, e.spitch): the turn is shared out over them by their ticks. `atOnce`: what it had still to walk is dropped.
void walkTo(RemotePlayer& e, std::vector<MoveStep> steps, float fromYaw, float fromPitch, bool atOnce) {
    if (atOnce) e.path.clear(), e.pathLeft = 0.0;
    int total = 0, done = 0;
    for (const MoveStep& s : steps) total += s.ticks;
    for (MoveStep& s : steps) {
        done += s.ticks;
        const float part = total > 0 ? static_cast<float>(done) / static_cast<float>(total) : 1.0f;
        float turn = std::fmod(e.syaw - fromYaw, 360.0f);
        turn += turn < -180.0f ? 360.0f : turn >= 180.0f ? -360.0f : 0.0f;
        s.yaw = fromYaw + turn * part;
        s.pitch = fromPitch + (e.spitch - fromPitch) * part;
    }
    e.addMoves(steps);
}

// CommonPlayerSpawnInfo (the login and the respawn): the dimension's type and name, the game mode and the previous one (a varint, 0 for none),
// flat or not, the place of the last death (a GlobalPos: a bool, then the dimension and the block), the portal cooldown and the sea level.
struct SpawnInfo {
    int dimensionType = 0;
    std::string dimension;
    int gameType = 0;
    std::optional<LastDeath> lastDeath;
};

SpawnInfo readSpawnInfo(Reader& r) {
    SpawnInfo s;
    s.dimensionType = r.varint();
    s.dimension = r.string();
    s.gameType = r.varint();
    r.varint();  // the previous game mode
    r.boolean();
    if (r.boolean()) {
        LastDeath d;
        d.dimension = r.string();
        unpackBlockPos(r.i64(), d.x, d.y, d.z);
        s.lastDeath = d;
    }
    r.varint();  // the portal cooldown
    r.varint();  // the sea level
    return s;
}

// The block entities of a chunk, after its sections: a count, then each one's packed x and z (a byte, inside the chunk), its y, its type and its network NBT.
// A beacon among them goes to `beacon` (the chunk is read for its block: it is not in the level yet), one with any data to `entity`.
void readChunkBlockEntities(Reader& r, const Chunk& chunk, int cx, int cz, const BlockRegistry& registry, const std::function<void(int, int, int)>& beacon,
                            const std::function<void(int, int, int, int, NbtTag)>& entity) {
    const int n = r.varint();
    for (int i = 0; i < n && r.ok; ++i) {
        const int xz = r.u8(), y = r.i16();
        const int kind = r.varint();
        NbtTag data = readNetworkNbt(r);
        const int lx = xz >> 4, lz = xz & 15;
        if (r.ok && entity && !data.fields.empty()) entity(cx * 16 + lx, y, cz * 16 + lz, kind, std::move(data));
        if (r.ok && beacon && (registry.type(chunk.at(lx, y, lz)).name == "beacon" || registry.type(chunk.at(lx, y, lz)).name == "conduit")) beacon(cx * 16 + lx, y, cz * 16 + lz);
    }
    if (!r.ok) falcon::log::line("chunk %d, %d: its block entities do not read\n", cx, cz);
}

// The slots of the player's own menu (InventoryMenu) as the server numbers them: 0 the crafting result, 1-4 the crafting grid, 5-8 helmet to boots, 9-35 the inventory,
// 36-44 the hotbar, 45 the offhand. The number of the same slot in Inventory (0-8 hotbar, 9-35, 36 boots to 39 helmet, 40 offhand); -1 for the crafting slots.
int inventorySlotOfMenu(int menu) {
    if (menu >= 5 && menu <= 8) return 44 - menu;  // 5 helmet (39), 6 chestplate (38), 7 leggings (37), 8 boots (36)
    if (menu >= 9 && menu <= 35) return menu;
    if (menu >= 36 && menu <= 44) return menu - 36;
    if (menu == 45) return 40;
    return -1;
}

}  // namespace

#include "mount_seats.inc"

// Steps over a value of entity data by the number of its kind (EntityDataSerializers, in the order they are registered); false for a kind whose layout is not known here.
bool skipEntityDataValue(int serializer, Reader& r) {
    switch (serializer) {
        case 0: r.u8(); return r.ok;                                            // byte
        case 1: r.varint(); return r.ok;                                        // int
        case 2: r.varlong(); return r.ok;                                       // long
        case 3: r.f32(); return r.ok;                                           // float
        case 4: (void)r.string(); return r.ok;                                  // string
        case 5: (void)readNetworkNbt(r); return r.ok;                           // component
        case 6: if (r.boolean()) (void)readNetworkNbt(r); return r.ok;         // optional component
        case 8: r.u8(); return r.ok;                                            // boolean
        case 9: r.f32(); r.f32(); r.f32(); return r.ok;                         // rotations
        case 10: r.i64(); return r.ok;                                          // block position
        case 11: if (r.boolean()) r.i64(); return r.ok;                         // optional block position
        case 12: r.varint(); return r.ok;                                       // direction
        case 13: if (r.boolean()) r.skip(16); return r.ok;                      // optional living entity reference (a UUID)
        case 14: r.varint(); return r.ok;                                       // block state
        case 15: r.varint(); return r.ok;                                       // optional block state
        case 19: r.varint(); return r.ok;                                       // optional unsigned int
        case 18: r.varint(); r.varint(); r.varint(); return r.ok;               // villager data: type, profession, level
        case 20: r.varint(); return r.ok;                                       // pose
        case 21: case 22: case 23: case 24: case 25: case 26: case 27: case 28:
        case 29: case 30: case 31: case 32: r.varint(); return r.ok;            // the variants of animals (a holder of a registry each)
        case 33: if (r.boolean()) { (void)r.string(); r.i64(); } return r.ok;   // optional global position
        case 34: r.varint(); return r.ok;                                       // painting variant
        case 35: case 36: case 37: case 38: r.varint(); return r.ok;            // states of a sniffer, an armadillo, a copper golem, a copper block
        case 39: r.f32(); r.f32(); r.f32(); return r.ok;                        // a vector
        case 40: r.f32(); r.f32(); r.f32(); r.f32(); return r.ok;               // a quaternion
        case 42: case 43: r.varint(); return r.ok;                              // the arm that is the main one, a dye colour
        default: return false;
    }
}

int defaultSkinOf(const Uuid& id) {
    std::uint64_t msb = 0, lsb = 0;
    for (int i = 0; i < 8; ++i) {
        msb = (msb << 8) | id[static_cast<std::size_t>(i)];
        lsb = (lsb << 8) | id[static_cast<std::size_t>(8 + i)];
    }
    // UUID.hashCode: the two halves xored, then the two halves of that xored again (as signed 32-bit numbers).
    const std::int64_t hilo = static_cast<std::int64_t>(msb ^ lsb);
    const std::int32_t hash = static_cast<std::int32_t>(hilo >> 32) ^ static_cast<std::int32_t>(hilo);
    return ((hash % 18) + 18) % 18;  // Math.floorMod
}

// The kinds of value that need what this connection knows (the particle types, the item components).
bool MultiplayerClient::skipDataValue(int serializer, Reader& r) {
    switch (serializer) {
        case 16: return skipParticle(r, particleKinds_, componentIds_);
        case 17: {  // a list of particles (the particles of a potion's effects)
            const int n = r.varint();
            if (!r.ok || n < 0 || n > 4096) return false;
            for (int i = 0; i < n; ++i) {
                if (!skipParticle(r, particleKinds_, componentIds_)) return false;
            }
            return r.ok;
        }
        case 41: return skipResolvableProfile(r);
        default: return skipEntityDataValue(serializer, r);
    }
}

MultiplayerClient::MultiplayerClient(const BlockRegistry& registry) : registry_(registry) {}
MultiplayerClient::~MultiplayerClient() { close(); }

void MultiplayerClient::close() {
    connection_.close();
    phase_ = Phase::Closed;
}

void MultiplayerClient::start(const std::string& host, int port, const std::string& requestedName) {
    const std::string username = account_.name.empty() ? requestedName : account_.name;  // (a server in online mode knows the player by the account's name)
    username_ = username;
    // The id the server will call this player in a server that does not check accounts is made from the name; what is sent here is not looked at.
    if (account_.profileId.empty() || !parseUuid(account_.profileId, selfId_)) {
        for (std::size_t i = 0; i < selfId_.size(); ++i) selfId_[i] = static_cast<std::uint8_t>(0x46 + i * 7 + (i < username.size() ? username[i] : 0));
    }
    Writer hello;
    hello.varint(kProtocolVersion);
    hello.string(host);
    hello.u8(port >> 8);
    hello.u8(port);
    hello.varint(transferred_ ? 3 : 2);  // the intention: log in, or come from another server (ClientIntent)
    Writer login;
    login.string(username);
    login.uuid(selfId_);
    connection_.connectLater(host, port, {{0, hello.data}, {0, login.data}});
    phase_ = Phase::Login;
}

void MultiplayerClient::fail(const std::string& why, RemoteHandler* h) {
    if (phase_ == Phase::Closed) return;
    closeReason_ = why;
    phase_ = Phase::Closed;
    connection_.close();
    if (h != nullptr && h->disconnect) h->disconnect(why);
}

Bytes MultiplayerClient::clientInformation() const {
    Writer w;
    w.string(language);
    w.u8(static_cast<std::uint8_t>(viewDistance));  // the view distance asked for
    w.varint(chatShown);
    w.boolean(chatColors);
    w.u8(skinParts);
    w.varint(rightHanded ? 1 : 0);
    w.boolean(false);  // no text filtering
    w.boolean(true);   // in the server's list
    w.varint(particles);
    return w.data;
}

void MultiplayerClient::sendClientInformation(int target) {
    informationSent_ = clientInformation();
    connection_.send(target, informationSent_);
}

void MultiplayerClient::sendInformationChanges() {
    if (phase_ == Phase::Play && !informationSent_.empty() && clientInformation() != informationSent_) sendClientInformation(play_out::ClientInformation);
}

void MultiplayerClient::pump(RemoteHandler& h) {
    if (phase_ != Phase::Closed && joinResult_.valid() && joinResult_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) finishEncryption(h);
    if (keysResult_.valid() && keysResult_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        KeysResult keys = keysResult_.get();
        if (keys.ok) {
            chatKeys_ = std::move(keys.keys);
            haveChatKeys_ = true;
        } else {
            falcon::log::line("chat is not signed: %s\n", keys.error.c_str());
        }
    }
    if (haveChatKeys_ && !chatSessionSent_ && phase_ == Phase::Play) sendChatSession();
    tellBeacons(h);
    Packet p;
    int budget = 4000;
    while (phase_ != Phase::Closed && budget-- > 0 && connection_.poll(p)) {
        const Phase before = phase_;
        try {
            switch (phase_) {
                case Phase::Login: handleLogin(p, h); break;
                case Phase::Configuration: handleConfiguration(p, h); break;
                case Phase::Play: handlePlay(p, h); break;
                default: break;
            }
        } catch (const std::exception& e) {  // a packet that cannot be dealt with ends the connection with the reason, not the game
            const char* where = before == Phase::Login ? "login" : before == Phase::Configuration ? "configuration" : "play";
            std::fprintf(stderr, "[falcon] packet %d of the %s phase threw: %s\n", p.id, where, e.what());
            fail(std::string("Firecrest could not deal with a packet from the server (number ") + std::to_string(p.id) + " in the " + where + " phase: " + e.what() + ")", &h);
        }
    }
    if (phase_ != Phase::Closed && !connection_.open()) {
        Packet rest;
        if (!connection_.poll(rest)) fail(connection_.closedReason().empty() ? "the connection was closed" : connection_.closedReason(), &h);
    }
}

// ClientboundKeyPacket: the server wants the connection encrypted. A salt, its name, its public key, and whether it will ask the platform vendor who we are. The keys are worked out
// here (key_exchange.hpp), the platform vendor's session server is told that this account joins the server with them (which is what the server later asks it), and only then is the
// answer sent; the server then says when the encryption starts (Connection::applyOptions). The talk to the platform vendor is on another thread.
void MultiplayerClient::startEncryption(Reader& r, RemoteHandler& h) {
    KeyRequest request;
    request.salt = r.i64();
    request.serverName = r.string();
    const int n = r.varint();
    if (n >= 0 && static_cast<std::size_t>(n) <= r.left()) request.publicKey.assign(r.here(), r.here() + n);
    r.skip(static_cast<std::size_t>(std::max(0, n)));
    request.authenticate = r.boolean();
    const bool authenticate = request.authenticate;
    if (!r.ok || request.publicKey.empty()) {
        fail("the server's request for encryption cannot be read", &h);
        return;
    }
    // (a test of the exchange against tools/real_server --online, which asks no account service)
    const bool skipJoin = std::getenv("FALCON_TEST_SKIP_SESSION_JOIN") != nullptr;
    if (authenticate && account_.accessToken.empty() && !account_.freshToken && !skipJoin) {
        fail(signInOffered() ? "this server checks accounts (online mode): choose an account first, on the list of servers"
                             : "this server checks accounts (online mode), and Firecrest has no accounts yet: only servers with online-mode=false can be joined", &h);
        return;
    }
    Key32 secret;
    if (!randomBytes(secret.data(), secret.size())) {
        fail("the system cannot make a secret for the encryption", &h);
        return;
    }
    if (!agreeOnKeys(request, username_, kProtocolVersion, secret, loginKeys_)) {
        fail("the server's public key cannot be used", &h);
        return;
    }
    const std::string hash = loginKeys_.sessionHash;
    const std::string profile = account_.profileId;
    const auto tokenOf = [given = account_.accessToken, fresh = account_.freshToken](std::string& token, std::string& error) {
        token = given;
        return !fresh || fresh(token, error);
    };
    if (skipJoin) falcon::log::line("test login: session hash %s\n", hash.c_str());
    joinResult_ = std::async(std::launch::async, [authenticate, skipJoin, tokenOf, profile, hash]() -> std::string {
        if (!authenticate || skipJoin) return {};
        std::string token, error;
        if (tokenOf(token, error) && joinSession(token, profile, hash, error)) return {};
        return error.empty() ? "The session server refused the sign-in" : error;
    });
    if (authenticate && !skipJoin) {  // the key that signs chat is fetched meanwhile
        keysResult_ = std::async(std::launch::async, [tokenOf, profile]() {
            KeysResult result;
            std::string token;
            result.ok = tokenOf(token, result.error) && fetchChatKeys(token, profile, result.keys, result.error);
            return result;
        });
    }
}

// The dimension type the player is now in (login, respawn): its height decides how many sections a chunk has and where they start. The world here is
// always -64..320: a taller one is cut, a lower one (a server's old 0..256 world) sits in it at its own heights.
void MultiplayerClient::useDimensionType(int type) {
    const bool known = type >= 0 && static_cast<std::size_t>(type) < dimensionTypes_.size();
    const int minY = known ? dimensionTypes_[static_cast<std::size_t>(type)][0] : kMinY, height = known ? dimensionTypes_[static_cast<std::size_t>(type)][1] : kWorldHeight;
    firstSection_ = (minY - kMinY) / kSectionSize;
    sectionCount_ = std::clamp(height / kSectionSize, 0, 4096 / kSectionSize);
    skylight_ = !known || dimensionTypes_[static_cast<std::size_t>(type)][2] != 0;
}

void MultiplayerClient::finishEncryption(RemoteHandler& h) {
    const std::string refused = joinResult_.get();
    if (!refused.empty()) {
        fail(refused, &h);
        return;
    }
    Writer w;
    w.varint(static_cast<std::int32_t>(loginKeys_.publicKey.size()));
    w.raw(loginKeys_.publicKey);
    w.raw(loginKeys_.proof);
    if (!connection_.sendKeys(login_out::Key, w.data, loginKeys_.stream)) fail("the connection cannot be encrypted", &h);
}

// ServerboundChatSessionUpdatePacket: a new chat session (a random id) with the key that its messages are signed with, and the platform vendor's signature that the key is the account's.
void MultiplayerClient::sendChatSession() {
    chatSessionSent_ = true;
    if (!randomBytes(chatSessionId_.data(), chatSessionId_.size())) return;
    chatSessionId_[6] = static_cast<std::uint8_t>((chatSessionId_[6] & 0x0F) | 0x40);  // (a random UUID: version 4)
    chatSessionId_[8] = static_cast<std::uint8_t>((chatSessionId_[8] & 0x3F) | 0x80);
    chatIndex_ = 0;
    Writer w;
    w.uuid(chatSessionId_);
    w.i64(chatKeys_.expiresAtMillis);
    w.varint(static_cast<std::int32_t>(chatKeys_.publicKey.size()));
    w.raw(chatKeys_.publicKey);
    w.varint(static_cast<std::int32_t>(chatKeys_.signature.size()));
    w.raw(chatKeys_.signature);
    connection_.send(play_out::ChatSessionUpdate, w.data);
}

void MultiplayerClient::handleLogin(const Packet& p, RemoteHandler& h) {
    Reader r(p.body);
    switch (p.id) {
        case login_in::LoginDisconnect: fail(componentJsonToPlain(r.string()), &h); break;  // (login_disconnect has its text as JSON)
        case login_in::Key: startEncryption(r, h); break;
        case login_in::LoginFinished: {  // the profile (id, name, properties); then the configuration begins (the reader has said so to the server)
            selfId_ = r.uuid();
            username_ = r.string();
            phase_ = Phase::Configuration;
            sendClientInformation(0);
            Writer brand;
            brand.string("minecraft:brand");
            brand.string("falcon");
            connection_.send(config_out::CustomPayload, brand.data);
            break;
        }
        case login_in::CookieRequest: answerCookie(r, login_out::CookieResponse); break;
        default: break;  // (compression and the options are dealt with by the reader; plugin queries are not answered)
    }
}

void MultiplayerClient::handleConfiguration(const Packet& p, RemoteHandler& h) {
    Reader r(p.body);
    switch (p.id) {
        case config_in::CustomPayload:  // of the channels, the server's brand is kept
            if (r.string() == "minecraft:brand") serverBrand_ = r.string();
            break;
        case config_in::Disconnect: {
            fail("disconnected: " + plainText(readComponent(r)), &h);
            break;
        }
        case config_in::FinishConfiguration:
            connection_.send(config_out::FinishConfiguration, {});
            phase_ = Phase::Play;
            break;
        // (keep_alive, 4, is answered by the connection's reader thread)
        case config_in::Ping: {
            Writer w;
            w.i32(r.i32());
            connection_.send(config_out::Pong, w.data);
            break;
        }
        case config_in::RegistryData: {  // of the registries, the painting variants (name and size of each, in the order of their numbers) are kept
            const std::string registry = r.string();
            const int n = r.varint();
            const bool paintings = registry == "minecraft:painting_variant", enchantments = registry == "minecraft:enchantment";
            const bool dimensionTypes = registry == "minecraft:dimension_type";
            const bool clocks = registry == "minecraft:world_clock", patterns = registry == "minecraft:banner_pattern", biomes = registry == "minecraft:worldgen/biome", songs = registry == "minecraft:jukebox_song", chats = registry == "minecraft:chat_type";
            std::vector<std::string>* kept = registry.ends_with("_variant") && !paintings ? &registryNames_[registry.substr(registry.find(':') + 1)] : nullptr;
            if (kept != nullptr) kept->clear();
            const bool dialogs = registry == "minecraft:dialog";
            if (dialogs) dialogs_.clear();
            if (chats) chatTypes_.clear();
            if (clocks) worldClocks_.clear();
            if (songs) jukeboxSongs_.clear();
            if (patterns) componentIds_.bannerPatterns.clear();
            auto biomeNumbers = biomes && biomeIndex_ ? std::make_shared<std::vector<std::uint8_t>>() : nullptr;
            if (dimensionTypes) dimensionTypes_.clear();
            if (paintings) paintingVariants_.clear();
            if (enchantments) enchantments_.clear();
            for (int i = 0; i < n && r.ok; ++i) {
                const std::string entryName = r.string();
                if (enchantments) enchantments_.push_back(entryName);
                if (kept != nullptr) kept->push_back(entryName.starts_with("minecraft:") ? entryName.substr(10) : entryName);
                if (clocks) worldClocks_.push_back(entryName);
                if (songs) jukeboxSongs_.push_back(entryName);
                if (patterns) componentIds_.bannerPatterns.push_back(entryName);
                if (biomeNumbers) biomeNumbers->push_back(biomeIndex_(entryName));
                NbtTag data;
                const bool hasData = r.boolean();
                if (hasData) data = readNetworkNbt(r);
                if (chats) chatTypes_.push_back(chatDecorationOf(data));
                if (dialogs) dialogs_.emplace_back(entryName, data);
                if (dimensionTypes) dimensionTypes_.push_back({static_cast<int>(data.getInt("min_y", -64)), static_cast<int>(data.getInt("height", 384)), static_cast<int>(data.getInt("has_skylight", 1))});
                if (paintings && r.ok) {
                    PaintingVariantInfo info;
                    info.asset = data.getString("asset_id");
                    info.width = static_cast<int>(data.getInt("width", 1));
                    info.height = static_cast<int>(data.getInt("height", 1));
                    paintingVariants_.push_back(info);
                }
            }
            if (biomeNumbers) biomes_ = std::move(biomeNumbers);
            break;
        }
        case config_in::SelectKnownPacks: {  // none are known here, so the registries come in full
            Writer w;
            w.varint(0);
            connection_.send(config_out::SelectKnownPacks, w.data);
            break;
        }
        case config_in::ResourcePackPop: removeResourcePack(r, h); break;
        case config_in::ResourcePackPush: offerResourcePack(r, h); break;
        case config_in::CodeOfConduct: {  // its text; the server waits until it is accepted
            const std::string text = r.string();
            if (h.codeOfConduct) h.codeOfConduct(text);
            else acceptCodeOfConduct();
            break;
        }
        case config_in::Commands:
            if (!commands_.read(r)) falcon::log::line("the server's command tree could not be read: commands with messages go unsigned\n");
            break;
        case config_in::UpdateTags: readTags(r); break;
        case config_in::CookieRequest: answerCookie(r, config_out::CookieResponse); break;
        case config_in::StoreCookie: storeCookie(r); break;
        case config_in::Transfer: readTransfer(r, h); break;
        case config_in::ServerLinks: readLinks(r); break;
        case config_in::ShowDialog: {  // (no registries yet: always written out)
            const NbtTag dialog = readNetworkNbt(r);
            if (r.ok && h.dialog) h.dialog(dialog);
            break;
        }
        case config_in::ClearDialog:
            if (h.dialogGone) h.dialogGone();
            break;
        default: break;  // features ... are not needed to stand in a world
    }
}

const TeamInfo* MultiplayerClient::teamOfPlayer(const std::string& name) const {
    if (memberIndexDirty_) {
        memberIndex_.clear();
        for (const auto& [teamName, team] : teams_) {
            for (const std::string& member : team.members) memberIndex_[member] = &team;
        }
        memberIndexDirty_ = false;
    }
    const auto it = memberIndex_.find(name);
    return it == memberIndex_.end() ? nullptr : it->second;
}

// PlayerTabOverlay.getPlayerInfos: the list order (higher first), spectators last, then by team name, then by name ignoring case; the first `limit`.
std::vector<TabEntry> MultiplayerClient::tabList(std::size_t limit) const {
    struct Key {
        const TabEntry* entry;
        int order;
        int spectator;
        std::string team;
        std::string name;
    };
    std::vector<Key> keys;
    keys.reserve(tab_.size());
    for (const auto& [id, entry] : tab_) {
        if (!entry.listed) continue;
        const TeamInfo* team = teamOfPlayer(entry.name);
        std::string lowered = entry.name;
        for (char& c : lowered) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        keys.push_back({&entry, entry.order, entry.gameMode == 3 ? 1 : 0, team != nullptr ? team->name : std::string(), std::move(lowered)});
    }
    const auto before = [](const Key& a, const Key& b) {
        if (a.order != b.order) return a.order > b.order;
        if (a.spectator != b.spectator) return a.spectator < b.spectator;
        if (a.team != b.team) return a.team < b.team;
        return a.name < b.name;
    };
    const std::size_t shown = std::min(limit, keys.size());
    std::partial_sort(keys.begin(), keys.begin() + static_cast<std::ptrdiff_t>(shown), keys.end(), before);
    std::vector<TabEntry> out;
    out.reserve(shown);
    for (std::size_t i = 0; i < shown; ++i) out.push_back(*keys[i].entry);
    return out;
}

const TabEntry* MultiplayerClient::tabEntry(const Uuid& id) const {
    const auto it = tab_.find(id);
    return it == tab_.end() ? nullptr : &it->second;
}

StyledText MultiplayerClient::decoratedName(const Uuid& id) const {
    const TabEntry* e = tabEntry(id);
    if (e == nullptr) return {};
    const TeamInfo* team = teamOfPlayer(e->name);
    StyledText base = e->display.empty() ? StyledText{TextSpan{e->name}} : e->display;
    if (team == nullptr) return base;
    StyledText out = team->prefix;
    for (TextSpan span : base) {
        if (!span.hasColor && team->color >= 0 && team->color < 16) {
            span.rgb = formattingColor(team->color);
            span.hasColor = true;
        }
        out.push_back(std::move(span));
    }
    out.insert(out.end(), team->suffix.begin(), team->suffix.end());
    return out;
}

bool MultiplayerClient::nameTagVisible(const Uuid& id) const {
    const TabEntry* e = tabEntry(id);
    if (e == nullptr) return true;
    const TabEntry* self = tabEntry(selfId_);
    const TeamInfo* team = teamOfPlayer(e->name);
    const TeamInfo* own = self != nullptr ? teamOfPlayer(self->name) : nullptr;
    if (team == nullptr) return true;
    if (team->nameTagVisibility == "never") return false;
    if (team->nameTagVisibility == "hideForOwnTeam") return own != team;
    if (team->nameTagVisibility == "hideForOtherTeams") return own == team;
    return true;
}

void MultiplayerClient::clearWorld(RemoteHandler& h) {
    players_.clear();
    items_.clear();
    passengers_.clear();
    vehicle_ = -1;
    controlledEntity_ = -1;
    if (h.newWorld) h.newWorld();
    if (h.camera) h.camera(0);
}

void MultiplayerClient::injectPlayPacket(int id, const Bytes& body, RemoteHandler& h) {
    phase_ = Phase::Play;
    Packet p;
    p.id = id;
    p.body = body;
    handlePlay(p, h);
    tellBeacons(h);
}

void MultiplayerClient::tellBeacons(RemoteHandler& h) {
    std::vector<std::array<int, 3>> found;
    std::vector<BeaconInbox::Entity> entities;
    {
        const std::lock_guard<std::mutex> lock(beacons_->mutex);
        found.swap(beacons_->found);
        entities.swap(beacons_->entities);
    }
    for (const auto& e : entities)
        if (h.blockEntity && e.kind >= 0 && static_cast<std::size_t>(e.kind) < names_.blockEntities.size()) h.blockEntity(e.x, e.y, e.z, names_.blockEntities[static_cast<std::size_t>(e.kind)], e.data);
    for (const auto& [x, y, z] : found)
        if (h.beacon) h.beacon(x, y, z);
}

std::array<double, 3> MultiplayerClient::seatOf(const RemotePlayer& v, int index, int count) const {
    const std::string* typeName = mobName(v.type);
    const std::string name = typeName != nullptr ? *typeName : std::string();
    if (name.ends_with("_boat") || name.ends_with("_raft")) {
        BoatBody body;
        body.x = v.x;
        body.y = v.y;
        body.z = v.z;
        body.yaw = v.yaw;
        return body.seat(name.ends_with("_raft"), index, count);
    }
    float ax = 0.0f, ay = 0.5f, az = 0.0f;  // (a mount that is not in the table: about at its middle)
    for (const MountSeat& s : kMountSeats) {
        if (name != s.type) continue;
        const int slot = std::min(index, std::max(0, s.riders - 1));
        ax = s.seat[slot][0];
        ay = s.seat[slot][1];
        az = s.seat[slot][2];
    }
    const double angle = static_cast<double>(-v.yaw * 0.017453292f);  // Vec3.yRot
    return {v.x + ax * std::cos(angle) + az * std::sin(angle), v.y + ay - 0.6, v.z + az * std::cos(angle) - ax * std::sin(angle)};
}

void MultiplayerClient::tickPlayers() {
    for (auto& [id, item] : items_) {
        item.xo = item.x;
        item.yo = item.y;
        item.zo = item.z;
        ++item.age;
    }
    for (auto& [id, p] : players_) {
        if (id == controlledEntity_) continue;  // (its last place is kept by the one who moves it)
        p.yawO = p.yaw;
        p.pitchO = p.pitch;
        p.headYawO = p.headYaw;
        p.bodyYawO = p.bodyYaw;
        p.xo = p.x;
        p.yo = p.y;
        p.zo = p.z;
        const auto wrap = [](float degrees) {
            float d = std::fmod(degrees, 360.0f);
            if (d >= 180.0f) d -= 360.0f;
            if (d < -180.0f) d += 360.0f;
            return d;
        };
        if (projectilePhysics_.count(p.type) == 0 && (p.walkTrack() || p.walkPath())) {
        } else if (p.lerpSteps > 0 && projectilePhysics_.count(p.type) == 0) {  // InterpolationHandler.interpolate: a step of what is left of the way to where the server has it
            const double part = 1.0 / static_cast<double>(p.lerpSteps);
            p.x += (p.sx - p.x) * part;
            p.y += (p.sy - p.y) * part;
            p.z += (p.sz - p.z) * part;
            p.yaw += wrap(p.syaw - p.yaw) * static_cast<float>(part);
            p.pitch += (p.spitch - p.pitch) * static_cast<float>(part);
            --p.lerpSteps;
        }
        if (p.headSteps > 0) {
            p.headYaw += wrap(p.sheadYaw - p.headYaw) / static_cast<float>(p.headSteps);
            --p.headSteps;
        }
        const double dx = p.x - p.xo, dy = p.y - p.yo, dz = p.z - p.zo;
        p.deltaXO = p.deltaX;
        p.deltaYO = p.deltaY;
        p.deltaZO = p.deltaZ;
        p.deltaX = dx;
        p.deltaY = dy;
        p.deltaZ = dz;
        const bool player = isPlayerEntity(p);
        p.usingTicks = (p.livingFlags & 1) != 0 ? p.usingTicks + 1 : 0;
        if (player) p.cloak.tick(p.x, p.y, p.z, dx, dz, p.onGround && (p.entityFlags & 0x80) == 0 && p.pose != 3);  // ClientAvatarState.tick: the cape
        // LivingEntity.updateSwingTime: a swing takes six ticks
        p.swingO = p.swing;
        if (p.swinging) {
            if (++p.swingTicks >= p.swingDuration) {
                p.swingTicks = 0;
                p.swinging = false;
            }
        } else {
            p.swingTicks = 0;
        }
        p.swing = static_cast<float>(p.swingTicks) / static_cast<float>(p.swingDuration);
        if (player) {  // LivingEntity.tick and tickHeadTurn: the body turns toward the way it walks (backwards when the walk is more against the look than with it),
                       // at three tenths of the way a tick, and never more than 50 degrees from where they look; an arm swing turns it to the look
            float target = p.bodyYaw;
            if (static_cast<float>(dx * dx + dz * dz) > 0.0025000002f) {
                const float walk = static_cast<float>(std::atan2(dz, dx)) * 57.295776f - 90.0f;
                const float apart = std::abs(wrap(p.yaw) - walk);
                target = 95.0f < apart && apart < 265.0f ? walk - 180.0f : walk;
            }
            if (p.swing > 0.0f) target = p.yaw;
            p.bodyYaw += wrap(target - p.bodyYaw) * 0.3f;
            const float off = wrap(p.yaw - p.bodyYaw);
            if (std::abs(off) > 50.0f) p.bodyYaw += off - (off > 0.0f ? 1.0f : off < 0.0f ? -1.0f : 0.0f) * 50.0f;
            // Player.updateSwimAmount: into the swimming pose and out of it at 0.09 a tick
            p.swimAmountO = p.swimAmount;
            p.swimAmount = p.pose == 3 ? std::min(1.0f, p.swimAmount + 0.09f) : std::max(0.0f, p.swimAmount - 0.09f);
            const bool gliding = (p.entityFlags & 0x80) != 0;
            p.fallFlyingTicks = gliding ? p.fallFlyingTicks + 1 : 0;
            // ElytraAnimationState.tick: the wings go toward where they are held (folded, spread by the dive, or tucked in when crouching) by three tenths a tick
            p.elytraXO = p.elytraX;
            p.elytraYO = p.elytraY;
            p.elytraZO = p.elytraZ;
            float targetX = 0.2617994f, targetZ = -0.2617994f, targetY = 0.0f;
            if (gliding) {
                float spread = 1.0f;
                const double length = std::sqrt(dx * dx + dy * dy + dz * dz);
                if (dy < 0.0 && length > 0.0) spread = 1.0f - static_cast<float>(std::pow(-dy / length, 1.5));
                targetX = spread * 0.34906584f + (1.0f - spread) * targetX;
                targetZ = spread * -1.5707964f + (1.0f - spread) * targetZ;
            } else if (p.sneaking) {
                targetX = 0.6981317f;
                targetZ = -0.7853982f;
                targetY = 0.08726646f;
            }
            p.elytraX += (targetX - p.elytraX) * 0.3f;
            p.elytraY += (targetY - p.elytraY) * 0.3f;
            p.elytraZ += (targetZ - p.elytraZ) * 0.3f;
        }
        if (p.hurtTime > 0) --p.hurtTime;
        if (p.dying) ++p.deathTime;
        ++p.poseTicks;
        // LivingEntity.calculateEntityAnimation: how far it walked this tick sets how hard the legs swing
        p.walkSpeedO = p.walkSpeed;
        p.walkSpeed += (std::min(static_cast<float>(std::sqrt(dx * dx + dz * dz)) * 4.0f, 1.0f) - p.walkSpeed) * 0.4f;
        p.walkPosition += p.walkSpeed;
        if (const std::string* type = player ? nullptr : mobName(p.type); type != nullptr) {
            if (*type == "breeze") p.motion.play(p.pose == 6 ? MobClip::Jump : p.pose == 15 ? MobClip::Slide : p.pose == 16 ? MobClip::Shoot : p.pose == 17 ? MobClip::Inhale : MobClip::None);
            if ((*type == "camel" || *type == "camel_husk") && p.pose == 10) p.motion.play(MobClip::Sit, 2);
            MobMotionInput looks;
            looks.onGround = p.onGround;
            looks.inWater = !p.onGround;  // (ponytail: only a squid or axolotl asks, and the blocks are not at hand here)
            looks.moving = dx * dx + dy * dy + dz * dz > 1.0e-6 || p.yaw != p.yawO;
            looks.vx = dx, looks.vy = dy, looks.vz = dz;
            if (p.motion.seed == 0) p.motion.seed = static_cast<std::uint32_t>(p.entityId) * 2654435761u + 1u;
            p.motion.tick(*type, looks);
        }
    }
    // Entity.positionRider for what rides something (the server does not say where a passenger is; it follows its mount): a place on a boat, a minecart or a mount, from the table of
    // the game's passenger attachment points, less the rider's own 0.6, turned with the mount.
    for (auto& [id, p] : players_) p.vehicle = -1;
    for (const auto& [vehicleId, riders] : passengers_) {
        if (players_.count(vehicleId) == 0) continue;
        for (std::size_t i = 0; i < riders.size(); ++i) {
            const auto found = players_.find(riders[i]);
            if (found == players_.end() || riders[i] == controlledEntity_) continue;
            RemotePlayer& rider = found->second;
            const std::array<double, 3> at = seatOf(players_.at(vehicleId), static_cast<int>(i), static_cast<int>(riders.size()));
            rider.x = rider.sx = at[0];
            rider.y = rider.sy = at[1];
            rider.z = rider.sz = at[2];
            rider.lerpSteps = 0;
            rider.path.clear();
            rider.pathLeft = 0.0;
            rider.vehicle = vehicleId;
            rider.seatIndex = static_cast<int>(i);
        }
    }
    for (auto& [id, e] : players_) {  // what flies goes by its velocity (Projectile.tick without the world: no collisions, the server corrects the place)
        const auto physics = projectilePhysics_.find(e.type);
        if (physics == projectilePhysics_.end()) continue;
        if (e.vx == 0.0 && e.vy == 0.0 && e.vz == 0.0) continue;
        e.x += e.vx;
        e.y += e.vy;
        e.z += e.vz;
        e.vx *= static_cast<double>(physics->second.second);
        e.vy = e.vy * static_cast<double>(physics->second.second) - static_cast<double>(physics->second.first);
        e.vz *= static_cast<double>(physics->second.second);
        const double horizontal = std::sqrt(e.vx * e.vx + e.vz * e.vz);  // it points the way it goes
        e.yaw = static_cast<float>(std::atan2(e.vx, e.vz) * 57.29577951308232);
        e.pitch = static_cast<float>(std::atan2(e.vy, horizontal) * 57.29577951308232);
    }
}

void MultiplayerClient::handlePlay(const Packet& p, RemoteHandler& h) {
    Reader r(p.body);
    switch (p.id) {
        case play_in::Login: {  // our entity and the world we are in. A login after the first (a proxy that moves the player to another server) is a new world.
            selfEntity_ = r.i32();
            r.boolean();  // hardcore
            const int levels = r.varint();
            for (int i = 0; i < levels && r.ok && i < 1024; ++i) (void)r.string();
            r.varint();   // the most players
            r.varint();   // the chunk radius
            r.varint();   // the simulation distance
            r.boolean();
            r.boolean();
            r.boolean();
            const SpawnInfo spawn = readSpawnInfo(r);
            useDimensionType(spawn.dimensionType);
            if (r.ok) dimension_ = spawn.dimension;
            if (h.spawn) h.spawn(spawn.dimension, spawn.lastDeath);
            if (r.ok && h.gameMode) h.gameMode(spawn.gameType);  // (the game event tells only a later change)
            clearWorld(h);
            break;
        }
        case play_in::Respawn: {  // into another dimension is another world (the game then makes a new level); in the same one (after a death) it is not
            const SpawnInfo spawn = readSpawnInfo(r);
            useDimensionType(spawn.dimensionType);
            const int kept = r.u8();  // (1: the attributes, 2: the entity data)
            if (h.spawn) h.spawn(spawn.dimension, spawn.lastDeath);  // (where it died, for the recovery compass)
            if (r.ok && h.gameMode) h.gameMode(spawn.gameType);
            if (r.ok && h.respawned) h.respawned((kept & 1) != 0);
            if (r.ok && spawn.dimension != dimension_) {
                dimension_ = spawn.dimension;
                clearWorld(h);
            }
            break;
        }
        case play_in::Disconnect: fail("disconnected: " + plainText(readComponent(r)), &h); break;
        case play_in::StartConfiguration: {  // back to the configuration phase
            connection_.send(play_out::ConfigurationAcknowledged, {});
            phase_ = Phase::Configuration;
            clearWorld(h);
            break;
        }
        // (keep_alive, 45, is answered by the connection's reader thread)
        case play_in::Ping: {
            Writer w;
            w.i32(r.i32());
            connection_.send(play_out::Pong, w.data);
            break;
        }
        case play_in::PlayerPosition: {  // the server puts the player somewhere
            const int id = r.varint();
            PositionMoveRotation m = readPositionMoveRotation(r);
            const int relative = r.i32();
            if (!r.ok) break;
            if (h.teleport) h.teleport(m.x, m.y, m.z, m.dx, m.dy, m.dz, m.yaw, m.pitch, relative);
            // accept_teleportation: since 26.x it says where the player is now (the server compares it with what it asked for).
            const MoveState now = h.self ? h.self() : MoveState{m.x, m.y, m.z, m.yaw, m.pitch, false, false};
            Writer ack;
            ack.varint(id);
            ack.f64(now.x);
            ack.f64(now.y);
            ack.f64(now.z);
            ack.f32(now.yaw);
            ack.f32(now.pitch);
            connection_.send(play_out::AcceptTeleportation, ack.data);
            break;  // (the next tick's packet is compared with what was last sent, as in the game, so it says the new place again)
        }
        case play_in::PlayerRotation: {  // the server turns the player (a lobby's /tp rotation, a minigame), and is told the turn back
            const float yaw = r.f32();
            const bool relativeYaw = r.boolean();
            const float pitch = r.f32();
            const bool relativePitch = r.boolean();
            if (!r.ok || !h.rotate) break;
            h.rotate(yaw, relativeYaw, pitch, relativePitch);
            if (h.self) {
                const MoveState now = h.self();
                sendRotation(now.yaw, now.pitch, false, false);
            }
            break;
        }
        case play_in::PlayerLookAt: {  // /tp ... facing: look at a place, or at an entity's feet or eyes
            const int from = r.varint();
            double x = r.f64(), y = r.f64(), z = r.f64();
            if (r.boolean()) {
                const int id = r.varint(), at = r.varint();
                if (const auto it = players_.find(id); it != players_.end()) x = it->second.x, y = it->second.y + (at == 1 ? 1.62 : 0.0), z = it->second.z;  // ponytail: a mob's eyes taken as a player's
            }
            if (r.ok && h.lookAt) h.lookAt(from == 1, x, y, z);
            break;
        }
        case play_in::ChunkBatchStart: chunkBatchOpen_ = true; break;
        case play_in::ChunkBatchFinished: {  // say how many chunks a tick are welcome
            r.varint();
            Writer w;
            w.f32(20.0f);
            connection_.send(play_out::ChunkBatchReceived, w.data);
            chunkBatchOpen_ = false;
            break;
        }
        case play_in::LevelChunkWithLight: {
            const int cx = p.unpacked > 0 ? p.chunkX : r.i32(), cz = p.unpacked > 0 ? p.chunkZ : r.i32();
            if (!h.chunk) break;
            h.chunk({cx, cz}, [cx, cz, body = p.body, unpacked = p.unpacked, &registry = registry_, first = firstSection_, count = sectionCount_, skylight = skylight_, inbox = beacons_, biomes = biomes_]() -> std::shared_ptr<Chunk> {
                const Bytes plain = unpacked > 0 ? unpackPacket(body.data(), body.size(), unpacked) : Bytes();
                Reader data(unpacked > 0 ? plain : body);
                if (unpacked > 0) data.varint();  // (the id)
                data.skip(8);
                std::string error = "it does not unpack";
                std::shared_ptr<Chunk> chunk = data.ok ? decodeChunk(data, static_cast<int>(registry.stateCount()), error, first, count, biomes.get()) : nullptr;
                if (!chunk) {
                    falcon::log::line("chunk %d, %d: %s\n", cx, cz, error.c_str());
                    return nullptr;
                }
                readChunkBlockEntities(data, *chunk, cx, cz, registry, [&](int x, int y, int z) {
                    const std::lock_guard<std::mutex> lock(inbox->mutex);
                    inbox->found.push_back({x, y, z});
                }, [&](int x, int y, int z, int kind, NbtTag nbt) {
                    const std::lock_guard<std::mutex> lock(inbox->mutex);
                    inbox->entities.push_back({x, y, z, kind, std::move(nbt)});
                });
                if (data.ok) chunk->sentLight = decodeChunkLight(data, first, count, skylight);
                return chunk;
            });
            break;
        }
        case play_in::ForgetLevelChunk: {
            const std::int64_t v = r.i64();
            if (h.forget) h.forget({static_cast<int>(static_cast<std::int32_t>(v & 0xFFFFFFFF)), static_cast<int>(static_cast<std::int32_t>(v >> 32))});
            break;
        }
        case play_in::BlockEntityData: {  // a block entity's place, type and data; the game checks the block there
            int x, y, z;
            unpackBlockPos(r.i64(), x, y, z);
            const int kind = r.varint();
            const NbtTag data = readNetworkNbt(r);
            if (r.ok && h.beacon) h.beacon(x, y, z);
            if (r.ok && h.blockEntity && kind >= 0 && static_cast<std::size_t>(kind) < names_.blockEntities.size()) h.blockEntity(x, y, z, names_.blockEntities[static_cast<std::size_t>(kind)], data);
            break;
        }
        case play_in::BlockUpdate: {
            int x, y, z;
            unpackBlockPos(r.i64(), x, y, z);
            const int state = r.varint();
            if (r.ok && h.block) h.block(x, y, z, static_cast<Block>(state));
            break;
        }
        case play_in::SectionBlocksUpdate: {
            const std::int64_t section = r.i64();
            const int sx = static_cast<int>(section >> 42), sy = static_cast<int>(section << 44 >> 44), sz = static_cast<int>(section << 22 >> 42);
            const int n = r.varint();
            for (int i = 0; i < n && r.ok; ++i) {
                const std::int64_t entry = r.varlong();
                const int state = static_cast<int>(entry >> 12);
                const int lx = static_cast<int>((entry >> 8) & 15), lz = static_cast<int>((entry >> 4) & 15), ly = static_cast<int>(entry & 15);
                if (h.block) h.block(sx * 16 + lx, sy * 16 + ly, sz * 16 + lz, static_cast<Block>(state));
            }
            break;
        }
        case play_in::BlockChangedAck: {
            const int sequence = r.varint();
            if (r.ok && h.blockAck) h.blockAck(sequence);
            break;
        }
        case play_in::Commands: {      // the command tree (only to know which arguments are messages)
            if (!commands_.read(r)) falcon::log::line("the server's command tree could not be read: commands with messages go unsigned\n");
            break;
        }
        case play_in::ContainerSetContent: {      // only the player's own inventory (container 0) is followed
            const int container = r.varint();
            containerStates_[container] = r.varint();
            const int n = r.varint();
            bool known = true;
            std::vector<ItemStack> items;
            for (int i = 0; i < n && r.ok && known; ++i) {
                const ItemStack stack = readItemStack(r, componentIds_, known);
                if (container == 0) {
                    const int slot = inventorySlotOfMenu(i);
                    if (slot >= 0 && h.inventorySlot) h.inventorySlot(slot, stack);
                } else {
                    items.push_back(stack);
                }
            }
            if (container != 0 && r.ok && h.containerContent) {
                ItemStack carried;
                if (known) carried = readItemStack(r, componentIds_, known);
                h.containerContent(container, items, carried);
            }
            break;
        }
        case play_in::ContainerSetSlot: {
            const int container = r.varint();
            containerStates_[container] = r.varint();
            const int menuSlot = r.i16();
            bool known = true;
            const ItemStack stack = readItemStack(r, componentIds_, known);
            const int slot = inventorySlotOfMenu(menuSlot);
            if (r.ok && container == 0 && slot >= 0 && h.inventorySlot) h.inventorySlot(slot, stack);
            if (r.ok && container > 0 && h.containerSlot) h.containerSlot(container, menuSlot, stack);
            break;
        }
        case play_in::SetPlayerInventory: {
            const int slot = r.varint();
            bool known = true;
            const ItemStack stack = readItemStack(r, componentIds_, known);
            if (r.ok && slot >= 0 && slot <= 40 && h.inventorySlot) h.inventorySlot(slot, stack);
            break;
        }
        case play_in::SetHeldSlot: {
            const int slot = r.varint();
            if (r.ok && slot >= 0 && slot < 9 && h.heldSlot) h.heldSlot(slot);
            break;
        }
        case play_in::Sound: {  // an event at a place (the position is in eighths of a block)
            const int holder = r.varint();
            std::string name;
            if (holder == 0) {  // a sound that is not in the registry: written out
                name = r.string();
                if (r.boolean()) r.f32();
                if (name.compare(0, 10, "minecraft:") == 0) name.erase(0, 10);
            } else if (static_cast<std::size_t>(holder - 1) < soundNames_.size()) {
                name = soundNames_[static_cast<std::size_t>(holder - 1)];
            }
            const int source = r.varint();
            const double x = r.i32() / 8.0, y = r.i32() / 8.0, z = r.i32() / 8.0;
            const float volume = r.f32(), pitch = r.f32();
            r.i64();  // the seed
            if (r.ok && !name.empty() && h.sound) h.sound(name, source, x, y, z, volume, pitch);
            break;
        }
        case play_in::LevelEvent: {
            const int type = r.i32();
            int x, y, z;
            unpackBlockPos(r.i64(), x, y, z);
            const int data = r.i32();
            if (r.ok && h.levelEvent) h.levelEvent(type, x, y, z, data);
            break;
        }
        case play_in::OpenScreen: {  // a chest, a furnace ...: the id of the container, the number of its menu type, its title
            const int container = r.varint();
            const int type = r.varint();
            const StyledText title = readComponent(r);
            if (!r.ok) break;
            if (h.openContainer) h.openContainer(container, type, title);
            else sendContainerClose(container);
            break;
        }
        case play_in::MerchantOffers: {  // what a villager trades (the offers, its level and experience)
            TradeOffers offers;
            offers.containerId = r.varint();
            const int n = r.varint();
            bool whole = r.ok && n >= 0 && n < 4096;
            for (int i = 0; i < n && whole && r.ok; ++i) {
                TradeOffer offer;
                if (readTradeOffer(r, componentIds_, offer)) offers.offers.push_back(offer);
                else whole = false;  // one that cannot be read: the rest cannot be told apart, the ones before it are shown
            }
            if (whole && r.ok) {
                offers.level = r.varint();
                offers.xp = r.varint();
                offers.showProgress = r.boolean();
                offers.canRestock = r.boolean();
            }
            if (h.merchantOffers) h.merchantOffers(offers);
            break;
        }
        case play_in::ContainerClose: {  // the server closes what it opened
            const int container = r.varint();
            if (r.ok && container > 0 && h.containerClose) h.containerClose(container);
            break;
        }
        case play_in::ContainerSetData: {  // a number a menu shows (a furnace's fire and progress)
            const int container = r.varint();
            const int index = r.i16();
            const int value = r.i16();
            if (r.ok && container > 0 && h.containerData) h.containerData(container, index, value);
            break;
        }
        case play_in::SetCursorItem: {  // what the server says the cursor holds
            bool known = true;
            const ItemStack stack = readItemStack(r, componentIds_, known);
            if (r.ok && h.cursor) h.cursor(stack);
            break;
        }
        case play_in::SetEntityData: {  // entries of (index, kind of value, value) up to 0xFF. What is kept: the flags and the pose of an entity (a player sneaks, glides, swims), what a living
                     // one is doing (using an item), a player's skin parts and main arm, an armor stand's flags and poses, an item frame's rotation, the stack of an item or a frame
            const int entity = r.varint();
            const auto found = players_.find(entity);
            RemotePlayer* who = found != players_.end() ? &found->second : nullptr;
            const std::string* kind = who != nullptr && !isPlayerEntity(*who) ? mobName(who->type) : nullptr;
            const auto look = [&](int index, int value) {  // (RemotePlayer.looks)
                if (kind != nullptr && r.ok && index >= 16 && static_cast<std::size_t>(index - 16) < who->looks.size()) who->looks[static_cast<std::size_t>(index - 16)] = value;
            };
            while (r.ok) {
                const int index = r.u8();
                if (index == 0xFF || !r.ok) break;
                const int serializer = r.varint();
                if (serializer == 0) {  // a byte
                    const int value = r.u8();
                    if (!r.ok) break;
                    if (index == 0) {
                        if (who != nullptr) {
                            who->entityFlags = value;
                            who->sneaking = (value & 2) != 0 || who->pose == 5;
                        }
                        if (entity == selfEntity_ && h.selfFlags) h.selfFlags(value);
                    } else if (index == 8 && who != nullptr) {
                        who->livingFlags = value;
                    } else if (index == 15 && who != nullptr) {  // an armor stand's flags: small, has arms, no base plate, marker
                        who->standFlags = value;
                    } else if (index == 16 && who != nullptr && isPlayerEntity(*who)) {
                        who->skinParts = value;
                    } else {
                        look(index, value);
                    }
                } else if (entity == selfEntity_ && serializer == 1 && (index == 1 || index == 7)) {  // the player's own air and how long it has frozen
                    const int ticks = r.varint();
                    if (r.ok && index == 1 && h.airSupply) h.airSupply(ticks);
                    if (r.ok && index == 7 && h.frozenTicks) h.frozenTicks(ticks);
                } else if (entity == selfEntity_ && serializer == 3 && index == 17) {  // and its golden hearts
                    const float amount = r.f32();
                    if (r.ok && h.absorption) h.absorption(amount);
                } else if (serializer == 6 && index == 2 && kind != nullptr) {  // its custom name (optional)
                    const StyledText name = r.boolean() ? readComponent(r) : StyledText{};
                    if (r.ok) who->customName = name;
                } else if (serializer == 8 && index == 3 && kind != nullptr) {  // and whether it always shows
                    who->nameShown = r.u8() != 0;
                } else if (serializer == 20) {  // the pose
                    const int pose = r.varint();
                    if (who != nullptr && r.ok && index == 6) {
                        if (who->pose != pose) who->poseTicks = 0;
                        who->pose = pose;
                        who->sneaking = (who->entityFlags & 2) != 0 || pose == 5;
                    }
                } else if (serializer == 11 && index == 14) {  // the position of the bed a living thing sleeps in (optional)
                    const bool present = r.boolean();
                    int bx = 0, by = 0, bz = 0;
                    if (present) unpackBlockPos(r.i64(), bx, by, bz);
                    if (who != nullptr && r.ok) {
                        who->hasSleepPos = present;
                        who->sleepX = bx;
                        who->sleepY = by;
                        who->sleepZ = bz;
                    }
                } else if (serializer == 42) {  // the main arm: 0 is the left
                    const int arm = r.varint();
                    if (who != nullptr && r.ok && index == 15) who->mainArmLeft = arm == 0;
                } else if (serializer == 1 && index == 18 && kind != nullptr && (*kind == "pig" || *kind == "strider")) {  // the time of its boost
                    const int ticks = r.varint();
                    if (r.ok) who->boostTicks = ticks;
                } else if (serializer == 3 && index == 9 && kind != nullptr) {  // a living thing's health
                    const float health = r.f32();
                    if (r.ok) who->health = health;
                } else if (serializer == 3 && (index == 8 || index == 9) && kind != nullptr && *kind == "interaction") {  // Interaction's width and height
                    const float size = r.f32();
                    if (r.ok) (index == 8 ? who->boxWidth : who->boxHeight) = size;
                } else if (serializer == 8 && index == 10 && kind != nullptr && *kind == "interaction") {
                    who->answers = r.u8() != 0;
                } else if (serializer == 13) {  // whose pet it is
                    Uuid owner{};
                    if (r.boolean()) owner = r.uuid();
                    if (kind != nullptr && r.ok && index == 19) who->owner = owner;
                } else if (serializer == 18) {  // VillagerData
                    const int type = r.varint(), job = r.varint(), level = r.varint();
                    if (kind != nullptr && r.ok) who->villager = {type, job, level};
                } else if (serializer == 15 && index == 11 && kind != nullptr) {  // a cart's block
                    const int state = r.varint();
                    if (r.ok) who->cartBlock = state;
                } else if (serializer == 8) {
                    look(index, r.u8());
                } else if (serializer == 1 && index >= 16) {
                    look(index, r.varint());
                } else if (serializer == 12 || serializer == 15 || (serializer >= 21 && serializer <= 32) || (serializer >= 35 && serializer <= 38)) {  // a direction, an optional block state, a variant, a state
                    look(index, r.varint());
                } else if (serializer == 1 && index == 10) {  // an item frame's rotation (8 is the way it faces, 9 its item)
                    const int rotation = r.varint();
                    if (who != nullptr && r.ok) who->frameRotation = rotation;
                } else if (serializer == 9 && index >= 16 && index <= 21) {  // the pose of a part of an armor stand: three angles in degrees
                    const float x = r.f32(), y = r.f32(), z = r.f32();
                    if (who != nullptr && r.ok) who->standPose[static_cast<std::size_t>(index - 16)] = {x, y, z};
                } else if (serializer == 34) {  // a painting's variant: a holder of the registry (its number plus one; 0 would be the data written out, which is not read)
                    const int holder = r.varint();
                    if (who != nullptr && r.ok && holder > 0) who->variant = holder - 1;
                } else if (serializer == 7) {  // an item stack (the item of an item entity is entry 8)
                    bool known = true;
                    const ItemStack stack = readItemStack(r, componentIds_, known);
                    if (const auto item = items_.find(entity); item != items_.end() && index == 8 && r.ok) item->second.stack = stack;
                    if (who != nullptr && (index == 8 || index == 9) && r.ok) who->stack = stack;  // (an item frame's)
                    if (!known) break;
                } else if (!skipDataValue(serializer, r)) {
                    break;  // a kind of value whose layout is not known here: the rest of the entries cannot be told apart
                }
            }
            break;
        }
        case play_in::ClearTitles:
            if (const bool reset = r.boolean(); r.ok && h.clearTitles) h.clearTitles(reset);
            break;
        case play_in::SetActionBarText: {
            const StyledText text = readComponent(r);
            if (r.ok && h.chat) h.chat(text, {ChatSource::Kind::Overlay});
            break;
        }
        case play_in::SetSubtitleText:
        case play_in::SetTitleText: {
            const StyledText text = readComponent(r);
            if (r.ok && h.title) h.title(text, p.id == play_in::SetSubtitleText);
            break;
        }
        case play_in::SetTitlesAnimation: {
            const int fadeIn = r.i32(), stay = r.i32(), fadeOut = r.i32();
            if (r.ok && h.titleTimes) h.titleTimes(fadeIn, stay, fadeOut);
            break;
        }
        case play_in::SystemChat: {
            const StyledText text = readComponent(r);
            const bool overlay = r.boolean();
            if (h.chat) h.chat(text, {overlay ? ChatSource::Kind::Overlay : ChatSource::Kind::System});
            break;
        }
        case play_in::DisguisedChat: {  // the message and who it is from
            const StyledText text = readComponent(r);
            const StyledText line = readBoundChat(r, chatTypes_, text);
            if (r.ok && h.chat) h.chat(line, {ChatSource::Kind::Player});
            break;
        }
        case play_in::PlayerChat: {  // ClientboundPlayerChatPacket: its number among all, the sender, its number among theirs, the signature, the message, how it is shown
            r.varint();
            ChatSource source{ChatSource::Kind::Player};
            source.sender = r.uuid();
            r.varint();
            source.secure = false;
            if (r.boolean()) {  // a signed message: it counts as seen, and the server hears of it in the next message or, after sixty-four, on its own (ServerboundChatAckPacket)
                source.secure = true;  // ponytail: the signature is not checked against the sender's key
                MessageSignature signature{};
                for (std::uint8_t& b : signature) b = static_cast<std::uint8_t>(r.u8());
                if (r.ok && lastSeen_.addPending(signature) && lastSeen_.offset() > LastSeenTracker::kReportAfter) {
                    Writer ack;
                    ack.varint(lastSeen_.takeOffset());
                    connection_.send(play_out::ChatAck, ack.data);
                }
            }
            const std::string content = r.string();
            r.i64();  // when, and the salt
            r.i64();
            const int seen = r.varint();  // the messages the sender had seen: each a number, or a signature
            for (int i = 0; i < seen && r.ok; ++i) {
                if (r.varint() == 0) r.skip(256);
            }
            const bool changed = r.boolean();
            const StyledText text = changed ? readComponent(r) : StyledText{TextSpan{content}};  // (what the server made of it, where it changed it)
            const int filter = r.varint();  // 0 shown, 1 all of it held back, 2 parts of it
            if (filter == 2) r.skip(static_cast<std::size_t>(std::max(0, r.varint())) * 8);  // ponytail: those parts are shown all the same
            if (changed) {
                Reader again = r;
                source.asSigned = readBoundChat(again, chatTypes_, StyledText{TextSpan{content}});
            }
            const StyledText line = readBoundChat(r, chatTypes_, text);
            if (r.ok && filter != 1 && h.chat) h.chat(line, source);
            break;
        }
        case play_in::SetHealth: {
            const float health = r.f32();
            const int food = r.varint();
            const float saturation = r.f32();
            if (r.ok && h.health) h.health(health, food, saturation);
            break;
        }
        case play_in::Waypoint: {  // ClientboundTrackedWaypointPacket: 0 follow it, 1 no more, 2 it moved
            const int operation = r.varint();
            Waypoint w;
            if (r.boolean()) w.id = r.uuid();
            else w.name = r.string();
            w.style = r.string();
            if (r.boolean()) {
                const int red = r.u8(), green = r.u8(), blue = r.u8();
                w.color = red << 16 | green << 8 | blue;
            }
            const int kind = r.varint();
            w.kind = kind >= 0 && kind <= 3 ? static_cast<Waypoint::Kind>(kind) : Waypoint::Kind::None;
            if (kind == 1) w.x = r.varint(), w.y = r.varint(), w.z = r.varint();
            else if (kind == 2) w.x = r.varint(), w.z = r.varint();
            else if (kind == 3) w.angle = r.f32();
            if (!r.ok) break;
            const auto at = std::find_if(waypoints_.begin(), waypoints_.end(), [&](const Waypoint& o) { return o.id == w.id && o.name == w.name; });
            if (operation == 1) {
                if (at != waypoints_.end()) waypoints_.erase(at);
            } else if (at == waypoints_.end()) {
                if (operation == 0) waypoints_.push_back(std::move(w));
            } else if (operation == 0) {
                *at = std::move(w);
            } else if (at->kind == w.kind) {
                at->x = w.x, at->y = w.y, at->z = w.z, at->angle = w.angle;
            }
            break;
        }
        case play_in::SetCamera: {  // a spectator looks through this entity (their own number: no longer)
            const int entity = r.varint();
            if (r.ok && h.camera) h.camera(entity == selfEntity_ ? 0 : entity);
            break;
        }
        case play_in::SetExperience: {
            const float progress = r.f32();
            const int level = r.varint();
            if (r.ok && h.experience) h.experience(progress, level);
            break;
        }
        case play_in::GameEvent: {  // 3 changes the game mode, 4 is the game won
            const int event = r.u8();
            const float value = r.f32();
            if (event == 3 && h.gameMode) h.gameMode(static_cast<int>(value));
            if (event == 4 && h.gameWon) h.gameWon(value != 0.0f);  // (1: show the credits first)
            if (r.ok && event != 3 && event != 4 && h.gameEvent) h.gameEvent(event, value);
            break;
        }
        case play_in::PlayerAbilities: {
            const int flags = r.u8();
            const float flyingSpeed = r.f32();
            if (h.abilities) h.abilities((flags & 2) != 0, (flags & 4) != 0, (flags & 8) != 0, (flags & 1) != 0, r.ok ? flyingSpeed : 0.05f);
            break;
        }
        case play_in::PlayerInfoUpdate: {
            const int actions = r.u8();
            const int n = r.varint();
            for (int i = 0; i < n && r.ok; ++i) {
                const Uuid id = r.uuid();
                TabEntry& e = tab_[id];
                e.id = id;
                if (actions & 1) {  // add player: name and properties
                    e.name = r.string();
                    const int props = r.varint();
                    for (int k = 0; k < props && r.ok; ++k) {
                        const std::string property = r.string();
                        const std::string value = r.string();
                        if (r.boolean()) (void)r.string();  // (the signature)
                        if (property == "textures" && r.ok) {  // the skin: where it is, and which model it is for
                            if (const auto skin = parseTexturesProperty(value)) {
                                skinInfos_[id] = *skin;
                                skinsWanted_.erase(id);  // (fetched when they are seen: wantSkin)
                            }
                        }
                    }
                }
                if (actions & 2) {  // chat session
                    if (r.boolean()) {
                        r.skip(16);
                        r.i64();
                        r.skip(static_cast<std::size_t>(std::max(0, r.varint())));
                        r.skip(static_cast<std::size_t>(std::max(0, r.varint())));
                    }
                }
                if (actions & 4) e.gameMode = r.varint();
                if (actions & 8) e.listed = r.boolean();
                if (actions & 16) e.latency = r.varint();
                if (actions & 32) {
                    e.display = r.boolean() ? readComponent(r) : StyledText{};
                }
                if (actions & 64) e.order = r.varint();
                if (actions & 128) e.hat = r.boolean();  // the hat
            }
            break;
        }
        case play_in::PlayerInfoRemove: {
            const int n = r.varint();
            for (int i = 0; i < n && r.ok; ++i) tab_.erase(r.uuid());
            break;
        }
        case play_in::TabList: {  // the header and the footer
            tabHeader_ = readComponent(r);
            tabFooter_ = readComponent(r);
            break;
        }
        case play_in::SetPlayerTeam: {
            memberIndexDirty_ = true;
            const std::string name = r.string();
            const int method = r.u8();
            TeamInfo& t = teams_[name];
            t.name = name;
            if (method == 1) {
                teams_.erase(name);
                break;
            }
            if (method == 0 || method == 2) {
                // The parameters, in the order of the codec: the display name, the prefix and the suffix, how the name tags show and how bodies collide (both by
                // number), the colour (there or not), and the flags.
                (void)readComponent(r);
                t.prefix = readComponent(r);
                t.suffix = readComponent(r);
                static const char* const kVisibility[4] = {"always", "never", "hideForOtherTeams", "hideForOwnTeam"};
                const int visibility = r.varint();
                t.nameTagVisibility = visibility >= 0 && visibility < 4 ? kVisibility[visibility] : "always";
                static const char* const kCollision[4] = {"always", "never", "pushOtherTeams", "pushOwnTeam"};
                const int collision = r.varint();
                t.collisionRule = collision >= 0 && collision < 4 ? kCollision[collision] : "always";
                const bool hasColor = r.boolean();
                const int color = hasColor ? r.varint() : -1;
                t.color = color >= 0 && color < 16 ? color : -1;
                r.u8();  // friendly fire flags
            }
            if (method == 0 || method == 3 || method == 4) {
                const int n = r.varint();
                for (int i = 0; i < n && r.ok; ++i) {
                    const std::string member = r.string();
                    if (method == 4) t.members.erase(member);
                    else t.members.insert(member);
                }
            }
            break;
        }
        case play_in::AddEntity: {  // only players are followed
            const int id = r.varint();
            const Uuid uuid = r.uuid();
            const int type = r.varint();
            RemotePlayer pl;
            pl.entityId = id;
            pl.id = uuid;
            pl.x = pl.xo = r.f64();
            pl.y = pl.yo = r.f64();
            pl.z = pl.zo = r.f64();
            readLpVec3(r, pl.vx, pl.vy, pl.vz);
            pl.pitch = pl.pitchO = angleOf(r.i8());
            pl.yaw = pl.yawO = angleOf(r.i8());
            pl.headYaw = pl.headYawO = angleOf(r.i8());
            pl.data = r.varint();
            pl.type = type;
            pl.sx = pl.x;
            pl.sy = pl.y;
            pl.sz = pl.z;
            pl.syaw = pl.yaw;
            pl.spitch = pl.pitch;
            pl.sheadYaw = pl.headYaw;
            pl.bodyYaw = pl.bodyYawO = pl.headYaw;  // (handleAddEntity: the body starts facing the way the head does)
            if (r.ok && type == playerType_ && id != selfEntity_) players_[id] = pl;
            else if (r.ok && mobTypes_.count(type) != 0) players_[id] = pl;  // a mob that can be drawn: followed the same way
            if (r.ok && type >= 0 && static_cast<std::size_t>(type) < names_.entityTypes.size() && names_.entityTypes[static_cast<std::size_t>(type)] == "lightning_bolt" && h.lightning) h.lightning(pl.x, pl.y, pl.z);
            if (r.ok && type == itemType_) {
                RemoteItem item;
                item.entityId = id;
                item.x = item.xo = pl.x;
                item.y = item.yo = pl.y;
                item.z = item.zo = pl.z;
                items_[id] = item;
            }
            break;
        }
        case play_in::SetPassengers: {  // who rides a vehicle (the game ejects all of them and has the listed ones start riding it again)
            const int vehicle = r.varint();
            const int n = r.varint();
            std::vector<int> riders;
            for (int i = 0; i < n && r.ok && i < 64; ++i) riders.push_back(r.varint());
            if (!r.ok) break;
            const bool mine = std::find(riders.begin(), riders.end(), selfEntity_) != riders.end();
            for (auto it = passengers_.begin(); it != passengers_.end();) {  // (Entity.startRiding: whoever boards this vehicle is off the one it sat on before)
                if (it->first != vehicle) {
                    auto& list = it->second;
                    list.erase(std::remove_if(list.begin(), list.end(), [&riders](int e) { return std::find(riders.begin(), riders.end(), e) != riders.end(); }), list.end());
                    if (list.empty()) {
                        it = passengers_.erase(it);
                        continue;
                    }
                }
                ++it;
            }
            if (riders.empty()) passengers_.erase(vehicle);
            else passengers_[vehicle] = riders;
            if (mine) vehicle_ = vehicle;
            else if (vehicle_ == vehicle) vehicle_ = -1;
            break;
        }
        case play_in::MoveVehicle: {  // the server sets the vehicle the player drives
            const double x = r.f64(), y = r.f64(), z = r.f64();
            const float yaw = r.f32(), pitch = r.f32();
            if (r.ok && h.moveVehicle) h.moveVehicle(x, y, z, yaw, pitch);
            break;
        }
        case play_in::RemoveEntities: {
            const int n = r.varint();
            for (int i = 0; i < n && r.ok; ++i) {
                const int gone = r.varint();
                players_.erase(gone);
                items_.erase(gone);
                passengers_.erase(gone);
                if (vehicle_ == gone) vehicle_ = -1;
            }
            break;
        }
        case play_in::SetEntityMotion:
        case play_in::AddEntityMotion: {  // the velocity of an entity, or what is added to it (a blow, a blast: the player's own too)
            const int id = r.varint();
            const bool add = p.id == play_in::AddEntityMotion;
            double vx, vy, vz;
            readLpVec3(r, vx, vy, vz);
            if (r.ok && id == selfEntity_ && h.motion) h.motion(vx, vy, vz, add);
            if (const auto it = players_.find(id); it != players_.end() && r.ok) {
                it->second.vx = add ? it->second.vx + vx : vx;
                it->second.vy = add ? it->second.vy + vy : vy;
                it->second.vz = add ? it->second.vz + vz : vz;
            }
            break;
        }
        case play_in::TakeItemEntity: {  // an item was picked up (by anyone): it is gone
            const int item = r.varint();
            if (r.ok) items_.erase(item);
            break;
        }
        case play_in::MoveEntityPos:
        case play_in::MoveEntityPosRot:
        case play_in::MoveEntityRot: {  // move_entity_pos, move_entity_pos_rot, move_entity_rot
            const int id = r.varint();
            const auto it = id == controlledEntity_ ? players_.end() : players_.find(id);  // (the one this machine drives is not moved by the server)
            const auto item = items_.find(id);
            const bool flying = it != players_.end() && projectilePhysics_.count(it->second.type) != 0;  // (what flies is moved by its own velocity: the server's word is taken at once)
            bool onGround = false;
            bool atOnce = false;
            std::vector<MoveStep> steps;
            const float yawBefore = it != players_.end() ? it->second.syaw : 0.0f, pitchBefore = it != players_.end() ? it->second.spitch : 0.0f;
            if (p.id != play_in::MoveEntityRot) {
                MoveDelta d = readMoveDelta(r);
                onGround = d.onGround;
                atOnce = d.atOnce;
                if (it != players_.end() && r.ok) {
                    // (relative to where the server had it, not to where it is drawn; VecDeltaCodec: the server counts in 4096ths of a block from the last place)
                    const auto from = [](double at, double by) { return by == 0.0 ? at : (std::round(at * 4096.0) + by * 4096.0) / 4096.0; };
                    steps = std::move(d.steps);
                    for (MoveStep& s : steps) s.x = from(it->second.sx, s.x), s.y = from(it->second.sy, s.y), s.z = from(it->second.sz, s.z);
                    it->second.sx = from(it->second.sx, d.dx);
                    it->second.sy = from(it->second.sy, d.dy);
                    it->second.sz = from(it->second.sz, d.dz);
                    if (flying) {
                        it->second.x = it->second.sx;
                        it->second.y = it->second.sy;
                        it->second.z = it->second.sz;
                    }
                }
                if (item != items_.end() && r.ok) {
                    item->second.x += d.dx;
                    item->second.y += d.dy;
                    item->second.z += d.dz;
                }
            } else {
                onGround = r.boolean();  // (move_entity_rot has it before the angles; the others in the varint of the delta)
            }
            if (p.id != play_in::MoveEntityPos) {
                const float yaw = angleOf(r.i8()), pitch = angleOf(r.i8());
                if (it != players_.end() && r.ok) {
                    it->second.syaw = yaw;
                    it->second.spitch = pitch;
                    if (steps.empty() && (yaw != yawBefore || pitch != pitchBefore)) steps.push_back({it->second.sx, it->second.sy, it->second.sz});
                    if (flying) {
                        it->second.yaw = yaw;
                        it->second.pitch = pitch;
                    }
                }
            }
            if (!r.ok) break;
            if (it != players_.end()) it->second.onGround = onGround;
            if (it != players_.end() && !flying && !steps.empty()) walkTo(it->second, std::move(steps), yawBefore, pitchBefore, atOnce);
            if (item != items_.end()) item->second.onGround = onGround;
            break;
        }
        case play_in::TeleportEntity:    // a PositionMoveRotation, the relative flags (the bits of Relative), on ground
        case play_in::EntityPositionSync: {   // where the server really has an entity (sent now and then, so that the small moves in between never drift): a PositionPath, yaw, pitch, the head's yaw, on ground
            const int id = r.varint();
            PositionMoveRotation m;
            bool atOnce = false;
            float headYaw = 0.0f;
            std::vector<MoveStep> steps;
            if (p.id == play_in::TeleportEntity) {
                m = readPositionMoveRotation(r);
                const int relative = r.i32();
                if (const auto it = players_.find(id); it != players_.end() && relative != 0) {  // (Relative: X, Y, Z, Y_ROT, X_ROT: added to where the server had it)
                    if (relative & 1) m.x += it->second.sx;
                    if (relative & 2) m.y += it->second.sy;
                    if (relative & 4) m.z += it->second.sz;
                    if (relative & 8) m.yaw += it->second.syaw;
                    if (relative & 16) m.pitch += it->second.spitch;
                }
            } else {
                steps = readPositionPath(r, atOnce);
                if (!r.ok) break;
                m.x = steps.back().x;
                m.y = steps.back().y;
                m.z = steps.back().z;
                m.yaw = r.f32();
                m.pitch = r.f32();
                headYaw = r.f32();
            }
            const bool onGround = r.boolean();
            if (!r.ok) break;
            if (const auto it = id == controlledEntity_ ? players_.end() : players_.find(id); it != players_.end()) {
                RemotePlayer& e = it->second;
                const float yawBefore = e.syaw, pitchBefore = e.spitch;
                const bool there = !e.path.empty() && e.sx == m.x && e.sy == m.y && e.sz == m.z && e.syaw == m.yaw && e.spitch == m.pitch;  // (on its way there already)
                e.sx = m.x;
                e.sy = m.y;
                e.sz = m.z;
                e.syaw = m.yaw;
                e.spitch = m.pitch;
                e.onGround = onGround;
                if (p.id == play_in::EntityPositionSync) e.sheadYaw = headYaw, e.headSteps = 3;
                const double dx = m.x - e.x, dy = m.y - e.y, dz = m.z - e.z;
                if (projectilePhysics_.count(e.type) != 0 || dx * dx + dy * dy + dz * dz > 4096.0) {  // (handleEntityPositionSync: more than 64 blocks off is a jump, not an easing)
                    e.x = e.xo = m.x;
                    e.y = e.yo = m.y;
                    e.z = e.zo = m.z;
                    e.yaw = e.yawO = m.yaw;
                    e.pitch = e.pitchO = m.pitch;
                    e.lerpSteps = 0;
                    e.path.clear();
                    e.pathLeft = 0.0;
                } else if (!there) {
                    if (steps.empty()) steps.push_back({m.x, m.y, m.z});
                    walkTo(e, std::move(steps), yawBefore, pitchBefore, atOnce);
                }
            }
            if (const auto item = items_.find(id); item != items_.end()) {
                item->second.x = m.x;
                item->second.y = m.y;
                item->second.z = m.z;
                item->second.onGround = onGround;
            }
            break;
        }
        case play_in::EntityEvent: {  // 2 and its kin are a hit (the red flash), 3 is a death
            const int id = r.i32();
            const int status = static_cast<std::int8_t>(r.u8());
            if (const auto it = players_.find(id); it != players_.end() && r.ok) {
                if (status == 2 || status == 33 || status == 36 || status == 37 || status == 44) it->second.hurtTime = 10;
                if (const std::string* type = mobName(it->second.type); type != nullptr) {
                    if (status == 1 && *type == "rabbit") it->second.motion.play(MobClip::Hop, 15);
                    if (status == 4 && (*type == "iron_golem" || *type == "ravager" || *type == "hoglin" || *type == "zoglin")) it->second.motion.play(MobClip::Attack, 10);
                    if (status == 4 && *type == "creaking") it->second.motion.play(MobClip::Attack, 15);
                    if (status == 4 && *type == "warden") it->second.motion.clip = MobClip::None, it->second.motion.play(MobClip::Attack, 7);  // (Warden.handleEntityEvent: from the start again)
                }
                if (status == 3) {
                    it->second.dying = true;
                    it->second.hurtTime = 10;
                }
            }
            break;
        }
        case play_in::HurtAnimation: {
            const int id = r.varint();
            if (const auto it = players_.find(id); it != players_.end() && r.ok) it->second.hurtTime = 10;
            break;
        }
        case play_in::DamageEvent: {
            const int id = r.varint();
            if (const auto it = players_.find(id); it != players_.end() && r.ok) it->second.hurtTime = 10;
            break;
        }
        case play_in::RotateHead: {
            const int id = r.varint();
            const auto it = players_.find(id);
            const float yaw = angleOf(r.i8());
            if (it != players_.end() && r.ok) {
                it->second.sheadYaw = yaw;
                it->second.headSteps = 3;
            }
            break;
        }
        case play_in::SetEquipment: {  // what an entity holds and wears (slots in the game's order; the top bit says another follows)
            const int id = r.varint();
            const auto it = players_.find(id);
            for (int more = 1; more != 0 && r.ok;) {
                const int slotByte = r.u8();
                more = slotByte & 0x80;
                const int slot = slotByte & 0x7F;
                bool known = true;
                const ItemStack stack = readItemStack(r, componentIds_, known);
                if (!known) break;  // (a component that cannot be read: nothing more of the packet can be told apart)
                if (it != players_.end() && r.ok && slot >= 0 && slot < 8) it->second.equipment[static_cast<std::size_t>(slot)] = stack;
            }
            break;
        }
        case play_in::UpdateAttributes: {  // an entity's attributes, each a base and modifiers (0 add, 1 add times the base so far, 2 times one plus it)
            const int id = r.varint();
            const auto it = players_.find(id);
            const int count = r.varint();
            for (int i = 0; i < count && r.ok; ++i) {
                const int attribute = r.varint();
                const double base = r.f64();
                double add = 0.0, addBase = 0.0, total = 1.0;
                const int modifiers = r.varint();
                for (int k = 0; k < modifiers && r.ok; ++k) {
                    const std::string name = r.string();
                    const double amount = r.f64();
                    const int op = r.varint();
                    if (id == selfEntity_ && name == "minecraft:sprinting") continue;
                    if (op == 0) add += amount;
                    else if (op == 1) addBase += amount;
                    else total *= 1.0 + amount;
                }
                const double value = (base + add) * (1.0 + addBase) * total;  // (AttributeInstance.calculateValue)
                if (!r.ok || attribute < 0 || static_cast<std::size_t>(attribute) >= names_.attributes.size()) continue;
                const std::string& name = names_.attributes[static_cast<std::size_t>(attribute)];
                if (id == selfEntity_ && h.selfAttribute) h.selfAttribute(name, value);
                if (it != players_.end() && name.ends_with("movement_speed")) it->second.moveSpeed = value;
                if (it != players_.end() && name.ends_with("jump_strength")) it->second.jumpStrength = value;
            }
            break;
        }
        case play_in::Animate: {  // an arm swing
            const int id = r.varint();
            const int action = r.u8();
            const auto it = players_.find(id);
            if (it != players_.end() && (action == 0 || action == 3)) it->second.startSwing(action == 3, 6);  // LivingEntity.swing
            break;
        }
        default: handlePlayExtra(p, h); break;
    }
}

// ---------------------------------------------------------------------------------------------------------------
// Outgoing

void MultiplayerClient::sendMovement(const MoveState& s) {
    if (phase_ != Phase::Play) return;
    ++positionReminder_;
    const double dx = s.x - last_.x, dy = s.y - last_.y, dz = s.z - last_.z;
    const bool moved = dx * dx + dy * dy + dz * dz > 4.0E-8 || positionReminder_ >= 20;
    const bool rotated = s.yaw != last_.yaw || s.pitch != last_.pitch;
    const int flags = (s.onGround ? 1 : 0) | (s.horizontalCollision ? 2 : 0);
    Writer w;
    if (moved && rotated) {
        w.f64(s.x); w.f64(s.y); w.f64(s.z); w.f32(s.yaw); w.f32(s.pitch); w.u8(flags);
        connection_.send(play_out::MovePlayerPosRot, w.data);
    } else if (moved) {
        w.f64(s.x); w.f64(s.y); w.f64(s.z); w.u8(flags);
        connection_.send(play_out::MovePlayerPos, w.data);
    } else if (rotated) {
        w.f32(s.yaw); w.f32(s.pitch); w.u8(flags);
        connection_.send(play_out::MovePlayerRot, w.data);
    } else if (s.onGround != lastOnGround_ || s.horizontalCollision != lastHorizontal_) {
        w.u8(flags);
        connection_.send(play_out::MovePlayerStatusOnly, w.data);
    }
    if (moved) {
        last_.x = s.x;
        last_.y = s.y;
        last_.z = s.z;
        positionReminder_ = 0;
    }
    if (rotated) {
        last_.yaw = s.yaw;
        last_.pitch = s.pitch;
    }
    lastOnGround_ = s.onGround;
    lastHorizontal_ = s.horizontalCollision;
}

void MultiplayerClient::sendRotation(float yaw, float pitch, bool onGround, bool horizontalCollision) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.f32(yaw);
    w.f32(pitch);
    w.u8((onGround ? 1 : 0) | (horizontalCollision ? 2 : 0));
    connection_.send(play_out::MovePlayerRot, w.data);
    last_.yaw = yaw;  // (what a later movement packet compares with)
    last_.pitch = pitch;
}

void MultiplayerClient::sendMoveVehicle(double x, double y, double z, float yaw, float pitch, bool onGround) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.f64(x);
    w.f64(y);
    w.f64(z);
    w.f32(yaw);
    w.f32(pitch);
    w.boolean(onGround);
    connection_.send(play_out::MoveVehicle, w.data);
}

void MultiplayerClient::sendPaddleBoat(bool left, bool right) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.boolean(left);
    w.boolean(right);
    connection_.send(play_out::PaddleBoat, w.data);
}

void MultiplayerClient::sendInput(int flags) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.u8(flags);
    connection_.send(play_out::PlayerInput, w.data);
}

void MultiplayerClient::sendFlying(bool on) {  // ServerboundPlayerAbilitiesPacket (LocalPlayer.onUpdateAbilities)
    if (phase_ != Phase::Play) return;
    Writer w;
    w.u8(on ? 2 : 0);
    connection_.send(play_out::PlayerAbilities, w.data);
}

void MultiplayerClient::sendSprint(bool on) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(selfEntity_);
    w.varint(on ? 1 : 2);
    w.varint(0);
    connection_.send(play_out::PlayerCommand, w.data);
}

void MultiplayerClient::sendFallFlying() {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(selfEntity_);
    w.varint(6);  // START_FALL_FLYING (after STOP_SLEEPING, START/STOP_SPRINTING, START/STOP_RIDING_JUMP, OPEN_INVENTORY)
    w.varint(0);
    connection_.send(play_out::PlayerCommand, w.data);
}

void MultiplayerClient::sendTickEnd() {
    if (phase_ == Phase::Play) connection_.send(play_out::ClientTickEnd, {});
}

void MultiplayerClient::sendPlayerLoaded() {
    if (phase_ == Phase::Play) connection_.send(play_out::PlayerLoaded, {});
}

void MultiplayerClient::sendChat(const std::string& text) {
    if (phase_ != Phase::Play) return;
    const std::int64_t millis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    std::int64_t salt = 0;
    Bytes signature;
    const LastSeenTracker::Update seen = lastSeen_.generateAndApplyUpdate();  // (the messages of others that were seen: said now, and the signature covers them)
    if (chatSessionSent_ && haveChatKeys_) {  // SignedMessageLink and SignedMessageBody: what the signature covers, in the order the game feeds it
        std::uint8_t random[8];
        if (randomBytes(random, sizeof random)) {
            for (const std::uint8_t b : random) salt = (salt << 8) | b;
            const Bytes payload = chatSignaturePayload(selfId_, chatSessionId_, chatIndex_, salt, millis / 1000, text, seen.seen);
            std::string error;
            if (rsaSign(chatKeys_.privateKey, payload, signature, error)) ++chatIndex_;
            else falcon::log::line("a chat message could not be signed: %s\n", error.c_str());
        }
    }
    Writer w;
    w.string(text);
    w.i64(millis);
    w.i64(signature.empty() ? 0 : salt);
    w.boolean(!signature.empty());
    if (!signature.empty()) w.raw(signature);  // 256 bytes
    w.varint(seen.offset);  // LastSeenMessages.Update: how many came since the last one,
    w.u8(static_cast<int>(seen.acknowledged & 0xFF));  // which of the twenty are seen (a bit each, the oldest first),
    w.u8(static_cast<int>((seen.acknowledged >> 8) & 0xFF));
    w.u8(static_cast<int>((seen.acknowledged >> 16) & 0xFF));
    w.u8(seen.checksum);  // and the checksum of those
    connection_.send(play_out::Chat, w.data);
}

// A command: when it has message arguments (/msg, /say, /me ...), and there is a chat session, they are signed the way a chat message is (ServerboundChatCommandSignedPacket: the
// command, the time, the salt, a signature for each message argument and which messages of others were seen); otherwise the command goes as it is.
void MultiplayerClient::sendCommand(const std::string& text) {
    if (phase_ != Phase::Play) return;
    const std::vector<SignableArgument> arguments = commands_.signableArguments(text);
    if (!arguments.empty() && chatSessionSent_ && haveChatKeys_) {
        const std::int64_t millis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        std::uint8_t random[8];
        if (randomBytes(random, sizeof random)) {
            std::int64_t salt = 0;
            for (const std::uint8_t b : random) salt = (salt << 8) | b;
            const LastSeenTracker::Update seen = lastSeen_.generateAndApplyUpdate();
            std::vector<std::pair<std::string, Bytes>> signatures;
            int index = chatIndex_;
            bool signedAll = true;
            for (const SignableArgument& argument : arguments) {  // each message argument is a message of the chain
                Bytes signature;
                std::string error;
                const Bytes payload = chatSignaturePayload(selfId_, chatSessionId_, index, salt, millis / 1000, argument.value, seen.seen);
                if (!rsaSign(chatKeys_.privateKey, payload, signature, error)) {
                    falcon::log::line("a command could not be signed: %s\n", error.c_str());
                    signedAll = false;
                    break;
                }
                signatures.emplace_back(argument.name, std::move(signature));
                ++index;
            }
            if (signedAll) {
                chatIndex_ = index;
                Writer w;
                w.string(text);
                w.i64(millis);
                w.i64(salt);
                w.varint(static_cast<std::int32_t>(signatures.size()));
                for (const auto& [name, signature] : signatures) {
                    w.string(name);
                    w.raw(signature);
                }
                w.varint(seen.offset);
                w.u8(static_cast<int>(seen.acknowledged & 0xFF));
                w.u8(static_cast<int>((seen.acknowledged >> 8) & 0xFF));
                w.u8(static_cast<int>((seen.acknowledged >> 16) & 0xFF));
                w.u8(seen.checksum);
                connection_.send(play_out::ChatCommandSigned, w.data);
                return;
            }
        }
    }
    Writer w;
    w.string(text);
    connection_.send(play_out::ChatCommand, w.data);
}

void MultiplayerClient::sendRespawn() {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(0);  // perform respawn
    connection_.send(play_out::ClientCommand, w.data);
}

void MultiplayerClient::sendHeldSlot(int slot) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.i16(slot);
    connection_.send(play_out::SetCarriedItem, w.data);
}

void MultiplayerClient::sendDig(PlayerAction action, int x, int y, int z, int face) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(action);
    w.i64(packBlockPos(x, y, z));
    w.u8(kProtocolDirection[face % 6]);
    w.varint(++sequence_);
    connection_.send(play_out::PlayerAction, w.data);
}

void MultiplayerClient::sendUseItemOn(int x, int y, int z, int face, double cx, double cy, double cz, bool offHand) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(offHand ? 1 : 0);
    w.i64(packBlockPos(x, y, z));
    w.varint(kProtocolDirection[face % 6]);
    w.f32(static_cast<float>(cx));
    w.f32(static_cast<float>(cy));
    w.f32(static_cast<float>(cz));
    w.boolean(false);
    w.boolean(false);
    w.varint(++sequence_);
    connection_.send(play_out::UseItemOn, w.data);
}

void MultiplayerClient::sendAttack(int entityId) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(entityId);
    connection_.send(play_out::Attack, w.data);
}

void MultiplayerClient::sendInteract(int entityId, double dx, double dy, double dz, bool secondary, bool offHand) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(entityId);
    w.varint(offHand ? 1 : 0);
    writeLpVec3(w, dx, dy, dz);
    w.boolean(secondary);
    connection_.send(play_out::Interact, w.data);
}

void MultiplayerClient::sendTeleportToEntity(const Uuid& id) {  // (a spectator's menu)
    if (phase_ != Phase::Play) return;
    Writer w;
    w.uuid(id);
    connection_.send(play_out::TeleportToEntity, w.data);
}

void MultiplayerClient::sendSpectatorAction(int entityId) {  // (a spectator's click on an entity: to look through it)
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(entityId);
    connection_.send(play_out::SpectatorAction, w.data);
}

void MultiplayerClient::sendSwing() {
    if (phase_ != Phase::Play) return;
    connection_.send(play_out::Punch, {});  // ServerboundPunchPacket has no fields
}

void MultiplayerClient::sendCreativeSlot(int inventorySlot, const ItemStack& stack) {
    if (phase_ != Phase::Play) return;
    const int menuSlot = inventorySlot >= 0 && inventorySlot < 9 ? 36 + inventorySlot : inventorySlot < 36 ? inventorySlot : inventorySlot == 36 ? 8 : inventorySlot == 37 ? 7 : inventorySlot == 38 ? 6 : inventorySlot == 39 ? 5 : 45;
    Writer w;
    w.i16(menuSlot);
    writeItemStack(w, stack);
    connection_.send(play_out::SetCreativeModeSlot, w.data);
}

void MultiplayerClient::sendUseItem(float yaw, float pitch, bool offHand) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(offHand ? 1 : 0);
    w.varint(++sequence_);
    w.f32(yaw);
    w.f32(pitch);
    connection_.send(play_out::UseItem, w.data);
}

// ServerboundPlayerActionPacket for what has no block (drop, release use, swap hands): the position 0, the direction down, the sequence 0.
void MultiplayerClient::sendAction(PlayerAction action) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(action);
    w.i64(packBlockPos(0, 0, 0));
    w.u8(0);
    w.varint(0);
    connection_.send(play_out::PlayerAction, w.data);
}

// HashedStack: whether there is one, then its item, its count and the hashes of the components that differ from the item's own. The hashes are not worked out here (a
// stack with components is told without them and the server answers with what it really holds).
static void writeHashedStack(Writer& w, const ItemStack& stack) {
    if (stack.isEmpty()) {
        w.boolean(false);
        return;
    }
    w.boolean(true);
    w.varint(static_cast<int>(stack.item));
    w.varint(stack.count);
    w.varint(0);  // components added
    w.varint(0);  // components removed
}

void MultiplayerClient::sendContainerClick(int containerId, int slot, int button, int mode, const std::vector<std::pair<int, ItemStack>>& changed, const ItemStack& carried) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(containerId);
    w.varint(containerStates_[containerId]);
    w.i16(slot);
    w.u8(button);
    w.varint(mode);
    w.varint(static_cast<int>(changed.size()));
    for (const auto& [index, stack] : changed) {
        w.i16(index);
        writeHashedStack(w, stack);
    }
    writeHashedStack(w, carried);
    connection_.send(play_out::ContainerClick, w.data);
}

void MultiplayerClient::sendContainerButton(int containerId, int button) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(containerId);
    w.varint(button);
    connection_.send(play_out::ContainerButtonClick, w.data);
}

void MultiplayerClient::sendSelectTrade(int index) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(index);
    connection_.send(play_out::SelectTrade, w.data);
}

void MultiplayerClient::sendRenameItem(const std::string& name) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.string(name);
    connection_.send(play_out::RenameItem, w.data);
}

void MultiplayerClient::sendSetBeacon(int primary, int secondary) {
    if (phase_ != Phase::Play) return;
    Writer w;
    for (const int code : {primary, secondary}) {  // ServerboundSetBeaconPacket: two Optional<Holder<MobEffect>> (present, then the registry number)
        w.boolean(code > 0);
        if (code > 0) w.varint(code - 1);
    }
    connection_.send(play_out::SetBeacon, w.data);
}

void MultiplayerClient::sendContainerClose(int containerId) {
    if (phase_ != Phase::Play) return;
    Writer w;
    w.varint(containerId);
    connection_.send(play_out::ContainerClose, w.data);
}

}  // namespace falcon::net
