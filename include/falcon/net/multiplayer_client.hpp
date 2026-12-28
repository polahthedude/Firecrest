#pragma once

#include "falcon/net/connection.hpp"
#include "falcon/net/last_seen.hpp"
#include "falcon/net/pack_offer.hpp"
#include "falcon/net/play_extras.hpp"
#include "falcon/net/protocol_data.hpp"
#include "falcon/net/server_commands.hpp"
#include "falcon/net/session_auth.hpp"
#include "falcon/net/skin_fetcher.hpp"
#include "falcon/text/styled_text.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/cloak.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/mob_motion.hpp"

#include <optional>
#include <unordered_map>
#include <array>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace falcon::net {

using Uuid = std::array<std::uint8_t, 16>;

// The default skin of a player (PlayerSkin.get(UUID): the hash of the UUID, modulo the 18 skins; 0-8 slim, 9-17 wide) as BodyPose::skin counts them.
[[nodiscard]] int defaultSkinOf(const Uuid& id);
// Steps over one value of entity data by the number of its kind; false when that kind's layout is not known (the rest of the entries cannot then be read).
[[nodiscard]] bool skipEntityDataValue(int serializer, Reader& r);

// The account that plays: what a server in online mode asks to see. Without a token only a server that does not check accounts can be joined.
struct Account {
    std::string accessToken;  // the reference game's, for the platform vendor's servers (the launcher hands it over)
    std::string profileId;    // the account's id, with or without dashes
    std::string name;
    // Gives a token that is still good, or why there is none (net::Accounts::token; slow, so called on a thread). Used instead of accessToken when set.
    std::function<bool(std::string& token, std::string& error)> freshToken;
};

// One line of the player list (Tab).
struct TabEntry {
    Uuid id{};
    std::string name;
    StyledText display;  // the name as the server wants it shown (empty: the plain name)
    int gameMode = 0;
    bool listed = true;
    int latency = 0;     // milliseconds
    int order = 0;       // the list order: higher is further up
    bool hat = true;     // the hat layer of the skin is shown
};

// ServerboundPlayerActionPacket.Action by its number (since 26.3 CHANGE_DESTROY_DIRECTION came in at 1 and moved the rest up).
enum PlayerAction : int {
    kStartDestroy = 0, kChangeDestroyDirection = 1, kAbortDestroy = 2, kStopDestroy = 3, kDropAll = 4, kDropItem = 5, kReleaseUseItem = 6, kCancelUseItem = 7, kSwapHands = 8, kStab = 9
};

// Another player that the server tells us about.
struct MoveStep {  // a place on a move the server walked, and how many ticks it took to it
    double x = 0, y = 0, z = 0;
    float yaw = 0, pitch = 0;
    int ticks = 3;
};

struct RemotePlayer {
    static constexpr int kUntold = -0x7FFFFFFF;
    int entityId = 0;
    int type = -1;  // the entity type: a player's (isPlayerEntity), or a mob's that was asked to be followed (setMobTypes)
    double vx = 0, vy = 0, vz = 0;  // its velocity, per tick (a projectile flies by it between the server's words)
    int data = 0;                   // the data of the add packet (a painting's direction)
    int variant = -1;               // a painting's variant: its number in the server's registry
    ItemStack stack;                // what is in an item frame
    int frameRotation = 0;          // and how far it is turned (eighths of a turn)
    int standFlags = 0;             // an armor stand: 1 small, 4 has arms, 8 no base plate, 16 marker
    StyledText customName;          // the name the server gave it, and whether it always hangs over it (a lobby's writing is invisible stands with names)
    bool nameShown = false;
    // A mob's own entity data from entry 16 on, as numbers (what each means goes by its kind: remote_looks.hpp). A server sends only what is not the kind's default.
    std::array<int, 10> looks{kUntold, kUntold, kUntold, kUntold, kUntold, kUntold, kUntold, kUntold, kUntold, kUntold};
    std::array<int, 3> villager{kUntold, 0, 1};  // its type, profession and level (VillagerData)
    int cartBlock = 0;              // a cart's block in place of its own (a block state; 0: its own)
    float health = -1.0f;           // (not told: whole)
    int poseTicks = 0;              // how long it has been in its pose
    Uuid owner{};                   // whose pet it is (TamableAnimal's entry 19)
    float boxWidth = 1.0f, boxHeight = 1.0f;  // an interaction entity's box, and whether it answers with a swing
    bool answers = false;
    [[nodiscard]] int look(int entry, int otherwise = 0) const {
        const int v = looks[static_cast<std::size_t>(entry - 16)];
        return v == kUntold ? otherwise : v;
    }
    std::array<std::array<float, 3>, 6> standPose{{{0, 0, 0}, {0, 0, 0}, {-10, 0, -10}, {-10, 0, 10}, {-1, 0, -1}, {1, 0, 1}}};  // head, body, left arm, right arm, left leg, right leg (degrees)
    Uuid id{};
    double x = 0, y = 0, z = 0;
    double xo = 0, yo = 0, zo = 0;
    float yaw = 0, pitch = 0, headYaw = 0;
    float yawO = 0, pitchO = 0, headYawO = 0;
    // Where the server last put it (what its next relative move adds to) and how many ticks are left to ease there: what the game's InterpolationHandler does, three steps a move.
    double sx = 0, sy = 0, sz = 0;
    float syaw = 0, spitch = 0, sheadYaw = 0;
    int lerpSteps = 0, headSteps = 0;
    float bodyYaw = 0, bodyYawO = 0;  // where a player's body faces (LivingEntity.yBodyRot): it follows the way they walk, the head turns on it
    // What is held and worn, by EquipmentSlot (the game's order): main hand, off hand, feet, legs, chest, head, body, saddle.
    std::array<ItemStack, 8> equipment;
    // Its movement speed and jump strength (update_attributes, modifiers applied; -1 not told): a server's horse ridden from here goes by them.
    double moveSpeed = -1.0, jumpStrength = -1.0;
    int boostTicks = 0;  // a pig's or strider's boost the server started (entity data 18, ItemBasedSteering): taken up by the one who rides it here
    bool onGround = true;
    bool sneaking = false;
    // The swing of an arm (LivingEntity.swing / updateSwingTime): six ticks, started by the animate packet; `swing` is how far it is (0..1), `swingO` how far it was a tick ago.
    float swing = 0.0f, swingO = 0.0f;
    bool swinging = false, swingOffHand = false;
    int swingTicks = 0;
    // What the entity data says of a player (and of other living things): its pose (Entity.Pose by number: 1 gliding, 2 sleeping, 3 swimming, 5 crouching), the flags of entity data 0
    // (on fire 1, crouching 2, sprinting 8, swimming 16, invisible 32, glowing 64, gliding 128), of 8 (using an item 1, in the off hand 2), the parts of the skin that are shown (16)
    // and the arm that is the main one (15).
    int pose = 0;
    int entityFlags = 0;
    int livingFlags = 0;
    int skinParts = 0x7F;
    bool mainArmLeft = false;
    // Worked out each tick like the game does: how far into the swimming pose (Player.swimAmount), how long it has glided, how the elytra's wings are held (ElytraAnimationState),
    // the red flash of a hit and how long it has been dying.
    float swimAmount = 0.0f, swimAmountO = 0.0f;
    int fallFlyingTicks = 0;
    float elytraX = 0.2617994f, elytraY = 0.0f, elytraZ = -0.2617994f;
    float elytraXO = 0.2617994f, elytraYO = 0.0f, elytraZO = -0.2617994f;
    double deltaX = 0.0, deltaY = 0.0, deltaZ = 0.0;  // how far it moved in the last tick (what the game uses as its motion for the wings and the body's lean)
    double deltaXO = 0.0, deltaYO = 0.0, deltaZO = 0.0;
    int hurtTime = 0;
    bool dying = false;
    int deathTime = 0;
    int vehicle = -1;       // the entity it sits on (from set_passengers), -1 for none
    int seatIndex = 0;      // and which place on it
    float walkPosition = 0.0f, walkSpeed = 0.0f, walkSpeedO = 0.0f;
    bool hasSleepPos = false;  // the bed it sleeps in (entity data 14): the block of the bed
    int sleepX = 0, sleepY = 0, sleepZ = 0;
    int usingTicks = 0;  // how long it has been using an item (LivingEntity.getTicksUsingItem): the drawing of a crossbow goes by it
    // The moves still to be walked, one after the other (SteppedInterpolationHandler), the ticks they take together and how much of the first is done; and a cart's
    // places on its rails (NewMinecartBehavior): those of these three ticks and those that came since.
    std::vector<MoveStep> path;
    double pathLeft = 0.0, pathDone = 0.0;
    std::vector<CartStep> cartSteps, cartPending;
    int cartTick = 0;
    int swingDuration = 6;
    int leashHolder = 0;  // who holds its lead (an entity's number; 0: nobody)
    void startSwing(bool offHand, int duration);
    void addMoves(const std::vector<MoveStep>& steps);
    bool walkPath();   // a tick of it; false: there was nothing to walk
    bool walkTrack();
    MobMotion motion;  // a mob's looks from tick to tick (its wings, tentacles, the keyframed moments)
    CloakState cloak;  // where its cape hangs from and how it has walked (the cape sways by them)
};

// An item lying in the world (an item entity the server tells about).
struct RemoteItem {
    int entityId = 0;
    ItemStack stack;
    double x = 0, y = 0, z = 0;
    double xo = 0, yo = 0, zo = 0;
    int age = 0;  // ticks since it appeared (it bobs and spins by this)
    bool onGround = false;
};

// A kind of painting the server's registry has: the name of its picture ("ns:kebab") and its size in blocks.
struct PaintingVariantInfo {
    std::string asset;
    int width = 1;
    int height = 1;
};

// A scoreboard team: its prefix, suffix and colour go round the names of its members (the name tags and the player list).
struct TeamInfo {
    std::string name;
    StyledText prefix, suffix;
    int color = -1;  // ChatFormatting index 0..15, or -1
    std::string nameTagVisibility = "always", collisionRule = "always";
    std::set<std::string> members;
};

// A dot of the locator bar: a player or another thing the server lets this one know the way to.
struct Waypoint {
    enum class Kind { None, Block, Chunk, Angle };  // how exactly: its block, its chunk, or only the direction
    Uuid id{};
    std::string name;   // instead of the id
    std::string style;  // "minecraft:default"
    int color = -1;
    Kind kind = Kind::None;
    int x = 0, y = 0, z = 0;
    float angle = 0.0f;  // radians
};

// Where a line of chat comes from.
struct ChatSource {
    enum class Kind { System, Overlay, Player };  // the game's own words, the same over the hotbar, or what somebody said
    Kind kind = Kind::System;
    Uuid sender{};          // a player's
    bool secure = true;     // signed, and shown as it was written
    StyledText asSigned{};  // where the server changed a signed message: the line as it was written
};

// What the client says each game tick about the body.
struct MoveState {
    double x = 0, y = 0, z = 0;
    float yaw = 0, pitch = 0;
    bool onGround = false;
    bool horizontalCollision = false;
};

// Where the server says the player last died (CommonPlayerSpawnInfo.lastDeathLocation): the dimension's name and the block.
struct LastDeath {
    std::string dimension;
    int x = 0, y = 0, z = 0;
};

// What the world has to do for the packets the server sends. Called from pump(), on the thread that calls it.
// One of the links a server gives (ServerLinks.Entry): a known kind by the key of its name ("known_server_link.website"), or a text of its own.
struct ServerLink {
    std::string key;
    NbtTag label;
    std::string url;
};

struct RemoteHandler {
    std::function<void(const std::string& host, int port)> transfer;  // the server sends the player to another one
    std::function<void(const NbtTag& dialog)> dialog;                 // a dialog to show, written out; and the one that is up is to go
    std::function<void()> dialogGone;
    std::function<void(ChunkPos, std::shared_ptr<const BiomeGrid>)> chunkBiomes;  // a chunk's biomes, changed
    std::function<void(int x, int y, int z, Block block)> transientBlock;         // drawn there until the chunk's mesh has it
    std::function<MoveState()> self;  // where the player is now (to confirm a teleport with)
    // A chunk, still as the server packed it: the function unpacks it (on any thread; null when it does not read). Until it has been called the
    // block changes that come for the chunk are the receiver's to keep.
    std::function<void(ChunkPos, std::function<std::shared_ptr<Chunk>()>)> chunk;
    std::function<void(ChunkPos)> forget;
    std::function<void(int, int, int, Block)> block;
    std::function<void(int sequence)> blockAck;  // the server has dealt with the player's digging and putting down up to this number
    // A beacon the server tells of: a chunk's block entity whose block is a beacon, or a block_entity_data packet (for which the block is not read here). Only its place is kept.
    std::function<void(int x, int y, int z)> beacon;
    // The server moves the player: absolute values (the relative parts have been resolved). The player must be moved to these and left like this.
    // `relative` has a bit for every part that is added to what the player has (x 1, y 2, z 4, yaw 8, pitch 16, dx 32, dy 64, dz 128).
    std::function<void(double x, double y, double z, double dx, double dy, double dz, float yaw, float pitch, int relative)> teleport;
    std::function<void(double vx, double vy, double vz, bool add)> motion;  // the player's velocity, or what is added to it (a blow, a blast)
    std::function<void(const StyledText&, const ChatSource&)> chat;
    // The titles (set_title_text 0, set_subtitle_text 1; set_action_bar_text goes to chat as an overlay), their times (set_titles_animation),
    // and clear_titles (`reset`: the times too).
    std::function<void(const StyledText&, bool subtitle)> title;
    std::function<void(int fadeIn, int stay, int fadeOut)> titleTimes;
    std::function<void(bool reset)> clearTitles;
    std::function<void(float health, int food, float saturation)> health;
    std::function<void(float progress, int level)> experience;
    std::function<void(int entity)> camera;  // a spectator looks through this entity (0: through their own eyes)
    std::function<void(int gameType)> gameMode;
    std::function<void(bool credits)> gameWon;
    std::function<void(bool flying, bool mayFly, bool instabuild, bool invulnerable, float flyingSpeed)> abilities;
    std::function<void(float yaw, bool relativeYaw, float pitch, bool relativePitch)> rotate;  // the server turns the player
    std::function<void(bool fromEyes, double x, double y, double z)> lookAt;
    std::function<void(int slot, const ItemStack&)> inventorySlot;  // a slot of the player's own inventory (numbered as Inventory is: 0-8 hotbar, 36-39 boots to helmet, 40 offhand)
    std::function<void(const std::string& event, int source, double x, double y, double z, float volume, float pitch)> sound;  // a sound event ("block.stone.place") at a place
    std::function<void(int type, int x, int y, int z, int data)> levelEvent;                                                      // a world event (2001: a block is broken, `data` its state)
    // The server's spawn information (the login, and each respawn): the dimension the player is in, and where it last died (none when the server has no such place).
    std::function<void(const std::string& dimension, const std::optional<LastDeath>& death)> spawn;
    std::function<void(int flags)> selfFlags;  // the flags every entity has, of the player: bit 0 on fire, bit 1 sneaking, bit 3 sprinting, bit 7 gliding
    // A container that is not the player's own: the server opens one (its id, the number of its menu type in the registry, its title), says what its slots hold (the menu's own
    // numbering: the container's slots, then the player's 27 and the hotbar), the numbers it shows (a furnace's fire), and closes it. `cursor` is the stack on the cursor.
    std::function<void(int id, int menuType, const StyledText& title)> openContainer;
    std::function<void(int id, const std::vector<ItemStack>& items, const ItemStack& carried)> containerContent;
    std::function<void(int id, int slot, const ItemStack&)> containerSlot;
    std::function<void(int id, int index, int value)> containerData;
    std::function<void(int id)> containerClose;
    std::function<void(const ItemStack&)> cursor;
    std::function<void(double x, double y, double z, float yaw, float pitch)> moveVehicle;  // the server puts the vehicle the player drives somewhere (ClientboundMoveVehiclePacket)
    std::function<void()> newWorld;  // the server puts the player in another world (a login on a proxy, a respawn to another dimension): what was of the old one is gone
    std::function<void(const TradeOffers&)> merchantOffers;  // a villager's window: what it offers
    std::function<void(bool keepAttributes)> respawned;  // a new body: its effects are told again, its attributes unless they were kept
    // What play_extras.hpp describes.
    std::function<void(std::int64_t gameTime, const std::vector<ClockUpdate>&)> time;
    std::function<void(int event, float value)> gameEvent;  // every game event but the game mode (3) and the win (4)
    std::function<void(const std::string& effect, int amplifier, int duration, int flags)> effect;  // on the player; flags: 1 ambient, 2 visible, 4 icon
    std::function<void(const std::string& effect)> effectGone;
    std::function<void(const std::string& attribute, double value)> selfAttribute;  // the player's own, modifiers applied (the sprint's left out: the body adds its own)
    std::function<void(float)> absorption;
    std::function<void(int)> airSupply, frozenTicks;
    std::function<void(const std::string& event, int source, int entity, float volume, float pitch)> entitySound;
    std::function<void(int source, const std::string& event)> stopSound;  // -1 and "": any
    std::function<void(const ParticlesPacket&)> particles;
    std::function<void(const ExplosionPacket&)> explosion;
    std::function<void(double x, double y, double z)> lightning;
    std::function<void(int x, int y, int z, int b0, int b1, int block)> blockEvent;
    std::function<void(int breaker, int x, int y, int z, int progress)> blockDestruction;
    std::function<void(int x, int y, int z, const std::string& kind, const NbtTag& data)> blockEntity;  // (its kind: "sign")
    std::function<void(const BossBarPacket&)> bossBar;
    std::function<void(int slot, const std::string& objective)> displayObjective;
    std::function<void(const ObjectivePacket&)> objective;
    std::function<void(const ScorePacket&)> score;
    std::function<void(const std::string& owner, const std::string& objective)> resetScore;
    std::function<void(int x, int y, int z, bool front)> openSign;
    std::function<void(int hand)> openBook;
    std::function<void(const std::string& group, int ticks)> cooldown;
    std::function<void(const BorderPacket&)> border;
    std::function<void(int container, int columns, int entity)> mountScreen;
    std::function<void(const MapPacket&)> map;
    std::function<void(const AdvancementsPacket&)> advancements;
    std::function<void(const std::string& tab)> advancementsTab;
    std::function<void(const std::vector<StatUpdate>&)> stats;
    std::function<void(const std::vector<RecipeBookEntry>&, bool replace)> recipesAdded;
    std::function<void(const std::vector<int>&)> recipesRemoved;
    std::function<void(const std::array<std::pair<bool, bool>, 4>&)> recipeBookSettings;
    std::function<void(int container, const RecipeDisplayInfo&)> ghostRecipe;
    std::function<void(const StationRecipesPacket&)> stationRecipes;
    std::function<void(const ServerPackOffer& offer)> resourcePack;  // one is offered: answerPack says how it goes
    std::function<void(const std::optional<Uuid>& id)> resourcePackGone;  // one is to be taken off, or all
    std::function<void(const std::string& text)> codeOfConduct;  // to be accepted before the server lets the player in (acceptCodeOfConduct)
    std::function<void(int slot)> heldSlot;                          // the server picks the hotbar slot in the hand
    std::function<void(const std::string&)> disconnect;
};

// The multiplayer protocol (26.4.1, protocol 779) as a client of a server that runs with online-mode=false: handshake, login, configuration, play. It keeps what the
// server tells about the other players, the player list and the teams, and hands the world's part to a RemoteHandler.
class MultiplayerClient {
public:
    enum class Phase { Connecting, Login, Configuration, Play, Closed };

    explicit MultiplayerClient(const BlockRegistry& registry);
    ~MultiplayerClient();
    // What the client information packet tells the server (ClientInformation): the options' language and render distance, which is how
    // many chunks round the player the server sends. Set before connect. 
    std::string language = "en_us";
    int viewDistance = 8;
    int chatShown = 0;        // 0 all, 1 commands only, 2 hidden
    bool chatColors = true;
    std::uint8_t skinParts = 0x7F;
    bool rightHanded = true;
    int particles = 0;        // 0 all, 1 decreased, 2 minimal
    // Tells the server when the five above changed since it was last told (they are the options').
    void sendInformationChanges();

    // Connects in the background, then sends the handshake and the login. A server that cannot be reached closes it with the reason (tick).
    void start(const std::string& host, int port, const std::string& username);
    // Takes in the packets that have come, once a frame.
    void pump(RemoteHandler& handler);
    void close();

    void setPlayerEntityType(int type) { playerType_ = type; }  // the number of ns:player in the entity type registry
    void setItemEntityType(int type) { itemType_ = type; }      // and of ns:item
    // Cookies: what a server asked to have kept for the next one it sends the player to. Carried over, the login says that this is such a transfer.
    [[nodiscard]] const std::map<std::string, Bytes>& cookies() const { return cookies_; }
    void carryCookies(std::map<std::string, Bytes> cookies) { cookies_ = std::move(cookies), transferred_ = true; }
    // The server's own dialogs (its minecraft:dialog registry and tags) and links; and the answer of a dialog's button (ServerboundCustomClickActionPacket).
    [[nodiscard]] const NbtTag* dialog(const std::string& id) const;
    [[nodiscard]] std::vector<std::string> dialogTag(const std::string& tag) const;
    [[nodiscard]] const std::vector<ServerLink>& links() const { return links_; }
    void sendCustomClick(const std::string& id, const NbtTag* payload);
    // The entity types that are followed besides players and items, by their number in the registry, with their names ("zombie"): mobs that can be drawn.
    void setMobTypes(std::map<int, std::string> types) { mobTypes_ = std::move(types); }
    [[nodiscard]] bool isPlayerEntity(const RemotePlayer& e) const { return e.type == playerType_; }
    // The entity types that fly (arrows, thrown things) with their gravity and drag per tick: between the server's positions they go by their velocity, as on the real client.
    void setProjectileTypes(std::map<int, std::pair<float, float>> physics) { projectilePhysics_ = std::move(physics); }
    // The names of the registry's enchantments, by number ("ns:sharpness"): for the clue of an enchanting table.
    [[nodiscard]] const std::string* enchantmentName(int id) const { return id >= 0 && static_cast<std::size_t>(id) < enchantments_.size() ? &enchantments_[static_cast<std::size_t>(id)] : nullptr; }
    [[nodiscard]] const PaintingVariantInfo* paintingVariant(int id) const { return id >= 0 && static_cast<std::size_t>(id) < paintingVariants_.size() ? &paintingVariants_[static_cast<std::size_t>(id)] : nullptr; }
    // The name of entry `number` of a registry the server sent in the configuration ("wolf_variant"), without its namespace; empty when it is not known.
    [[nodiscard]] std::string registryName(const std::string& registry, int number) const {
        const auto it = registryNames_.find(registry);
        return it != registryNames_.end() && number >= 0 && static_cast<std::size_t>(number) < it->second.size() ? it->second[static_cast<std::size_t>(number)] : std::string();
    }
    [[nodiscard]] const std::string* mobName(int type) const {
        const auto it = mobTypes_.find(type);
        return it == mobTypes_.end() ? nullptr : &it->second;
    }
    void setComponentIds(const ComponentIds& ids) { componentIds_ = ids; }
    void setAccount(const Account& account) { account_ = account; }  // before start()
    [[nodiscard]] bool encrypted() const { return connection_.encrypted(); }
    [[nodiscard]] bool chatSigned() const { return chatSessionSent_; }  // the chat is signed with the account's key (what a server that enforces secure profiles wants)
    void setRegistryNames(RegistryNames names) { names_ = std::move(names); }
    // Falcon's number for a biome by its name: a chunk's biomes are kept as those.
    void setBiomeIndex(std::function<std::uint8_t(const std::string&)> index) { biomeIndex_ = std::move(index); }
    [[nodiscard]] const std::string& dimension() const { return dimension_; }
    [[nodiscard]] std::string jukeboxSong(int id) const { return id >= 0 && id < static_cast<int>(jukeboxSongs_.size()) ? jukeboxSongs_[static_cast<std::size_t>(id)] : std::string(); }
    void setParticleKinds(std::unordered_map<int, ParticleData> kinds) { particleKinds_ = std::move(kinds); }  // what each particle type carries (see particleDataOf)
    void setSoundNames(std::vector<std::string> names) { soundNames_ = std::move(names); }  // by the number the game gives each sound event
    [[nodiscard]] Phase phase() const { return phase_; }
    [[nodiscard]] bool inPlay() const { return phase_ == Phase::Play; }
    [[nodiscard]] bool closed() const { return phase_ == Phase::Closed; }
    [[nodiscard]] const std::string& closeReason() const { return closeReason_; }
    [[nodiscard]] bool skylight() const { return skylight_; }  // the dimension the player is in has a sky
    [[nodiscard]] int blockSequence() const { return sequence_; }  // the number of the last act on a block that was told
    [[nodiscard]] int selfEntity() const { return selfEntity_; }
    [[nodiscard]] const Uuid& selfId() const { return selfId_; }
    // What the server says it runs (minecraft:brand in the configuration: "vanilla", "Paper" ...; empty until it says).
    [[nodiscard]] const std::string& serverBrand() const { return serverBrand_; }
    [[nodiscard]] const std::map<int, RemotePlayer>& players() const { return players_; }
    [[nodiscard]] RemotePlayer* entity(int id) {
        const auto it = players_.find(id);
        return it == players_.end() ? nullptr : &it->second;
    }
    // What the player sits in: the entity's number, or -1 (ClientboundSetPassengersPacket says who rides what; the first rider of a vehicle is the one who steers it).
    [[nodiscard]] int vehicle() const { return vehicle_; }
    // Entity.positionRider: where the feet of the index-th of `count` riders of this vehicle go (a boat's seats, or the game's passenger attachment table).
    [[nodiscard]] std::array<double, 3> seatOf(const RemotePlayer& vehicle, int index, int count) const;
    [[nodiscard]] const std::vector<int>* passengersOf(int vehicle) const {
        const auto it = passengers_.find(vehicle);
        return it == passengers_.end() ? nullptr : &it->second;
    }
    // An entity whose place this machine works out itself (the boat the player drives): what the server says of its movement is not followed, and tickPlayers leaves its last place alone.
    void setControlledEntity(int id) { controlledEntity_ = id; }
    [[nodiscard]] const std::map<int, RemoteItem>& items() const { return items_; }
    // The skin a player's profile names (null: none, so the default skin by their id), and the skins that finished downloading since the last call.
    [[nodiscard]] const SkinInfo* skinOf(const Uuid& id) const {
        const auto it = skinInfos_.find(id);
        return it == skinInfos_.end() ? nullptr : &it->second;
    }
    // This player is drawn (in the world or the list): their skin is fetched, once. (Not for everyone the server lists: that is hundreds of downloads.)
    void wantSkin(const Uuid& id) {
        if (const auto it = skinInfos_.find(id); it != skinInfos_.end() && skinsWanted_.insert(id).second) skins_.request(it->second);
    }
    void forgetSkins() { skinsWanted_.clear(), skins_.forget(); }
    [[nodiscard]] std::vector<SkinFetcher::Done> takeSkins() { return skins_.takeFinished(); }
    // The listed entries in the order the game shows them (list order, spectators last, team, name), the first `limit` of them (the game shows 80).
    [[nodiscard]] std::vector<TabEntry> tabList(std::size_t limit = 80) const;
    // The team a player is in by their name, or null (looked up in an index that is rebuilt when the teams change, so thousands of players cost nothing).
    [[nodiscard]] const TeamInfo* teamOfPlayer(const std::string& name) const;
    [[nodiscard]] const StyledText& tabHeader() const { return tabHeader_; }
    [[nodiscard]] const StyledText& tabFooter() const { return tabFooter_; }
    // The name of a player as it hangs over the head or stands in the list: the team's prefix and suffix round it, in the team's colour.
    [[nodiscard]] StyledText decoratedName(const Uuid& id) const;
    [[nodiscard]] const TabEntry* tabEntry(const Uuid& id) const;
    [[nodiscard]] bool nameTagVisible(const Uuid& id) const;
    // One game tick of the other players: they glide to where they were told to be and their limbs swing.
    void tickPlayers();
    // For tests: deals with a packet of the play phase as if the server had sent it (without a connection).
    void injectPlayPacket(int id, const Bytes& body, RemoteHandler& h);

    // Outgoing, from the local player.
    void sendMovement(const MoveState& s);        // every tick: the packet the game would send (position, rotation, both or neither)
    void sendInput(int flags);                    // forward 1, backward 2, left 4, right 8, jump 16, shift 32, sprint 64: when it changes
    void sendSprint(bool on);
    void sendFlying(bool on);                   // the player started or stopped flying (where the server allows it)
    void sendFallFlying();                      // the player opens their elytra (ServerboundPlayerCommandPacket START_FALL_FLYING)
    void sendTickEnd();
    void sendPlayerLoaded();
    void sendChat(const std::string& text);
    void sendCommand(const std::string& textWithoutSlash);
    void sendRespawn();
    void sendHeldSlot(int slot);
    void sendDig(PlayerAction action, int x, int y, int z, int face);  // start, abort or stop (finished) digging a block
    void sendUseItemOn(int x, int y, int z, int face, double cx, double cy, double cz, bool offHand = false);
    // The player uses something on an entity (ServerboundInteractPacket): the point that was hit, relative to the entity, and whether sneaking. A boat is boarded, a villager trades,
    // a frame takes the item, an armor stand is dressed ... all of it by the server's answer.
    void sendInteract(int entityId, double dx, double dy, double dz, bool secondary, bool offHand = false);
    void sendAttack(int entityId);  // the player hits this entity (ServerboundAttackPacket)
    void sendSwing();                                          // the arm swings (ServerboundPunchPacket: the main hand)
    void sendTeleportToEntity(const Uuid& id);
    void sendSpectatorAction(int entityId);
    [[nodiscard]] const std::vector<Waypoint>& waypoints() const { return waypoints_; }
    void sendCreativeSlot(int inventorySlot, const ItemStack& stack);  // creative mode: this slot of the inventory now holds this
    void sendContainerClose(int containerId);
    void sendContainerButton(int containerId, int button);  // a button of a menu (an enchanting table's three offers)
    void sendRotation(float yaw, float pitch, bool onGround, bool horizontalCollision);  // a rider turns (ServerboundMovePlayerPacket.Rot): every tick, nothing else of the player
    void sendMoveVehicle(double x, double y, double z, float yaw, float pitch, bool onGround);  // where the vehicle the player drives is (ServerboundMoveVehiclePacket)
    void sendPaddleBoat(bool left, bool right);  // the paddles of the boat the player drives (ServerboundPaddleBoatPacket)
    void sendSelectTrade(int index);                        // the offer of a villager that is chosen
    void sendRenameItem(const std::string& name);           // what is typed into an anvil's name box
    void sendSetBeacon(int primary, int secondary);         // a beacon's powers (each an effect's number + 1, 0: none)
    // A click in a menu (container 0 is the player's own): the slot, the button, the kind (ClickType's number), the slots it changed with what they hold now, the stack on the cursor.
    void sendContainerClick(int containerId, int slot, int button, int mode, const std::vector<std::pair<int, ItemStack>>& changed, const ItemStack& carried);
    void acceptCodeOfConduct();
    void answerPack(const Uuid& id, PackAnswer answer);  // what becomes of a resource pack that was offered
    // The items of one of the server's item tags ("minecraft:planks"), or null.
    // The patterns of a banner_pattern tag of the server ("no_item_required", "pattern_item/creeper"), in its order.
    [[nodiscard]] std::vector<std::string> patternTag(const std::string& name) const {
        const auto it = patternTags_.find(name);
        return it == patternTags_.end() ? std::vector<std::string>{} : it->second;
    }
    [[nodiscard]] const std::vector<std::uint16_t>* itemTag(const std::string& name) const {
        const auto it = itemTags_.find(name);
        return it == itemTags_.end() ? nullptr : &it->second;
    }
    void sendSignUpdate(int x, int y, int z, bool front, const std::array<std::string, 4>& lines);
    void sendEditBook(int slot, const std::vector<std::string>& pages, const std::string* title);  // (slot: 0-8 the hotbar, 40 the off hand; the title signs it)
    void sendPlaceRecipe(int container, int recipe, bool all);
    void sendRecipeSeen(int recipe);
    void sendRecipeBookSettings(int book, bool open, bool filtering);
    void sendRequestStats();
    void sendCrafterSlot(int container, int slot, bool enabled);
    void sendOpenMountInventory();
    void sendAdvancementsTab(const std::string& tab);  // ("": the screen is closed)
    void sendUseItem(float yaw, float pitch, bool offHand = false);  // the item in the hand is used (eaten, drawn, thrown)
    void sendAction(PlayerAction action);      // ServerboundPlayerActionPacket without a block: drop one or all, let go of a used item, swap with the offhand

private:
    void handleLogin(const Packet& p, RemoteHandler& h);
    void handleConfiguration(const Packet& p, RemoteHandler& h);
    void handlePlay(const Packet& p, RemoteHandler& h);
    void handlePlayExtra(const Packet& p, RemoteHandler& h);  // (play_extras.cpp)
    void offerResourcePack(Reader& r, RemoteHandler& h);
    void removeResourcePack(Reader& r, RemoteHandler& h);
    void readTags(Reader& r);
    std::map<std::string, std::vector<std::uint16_t>> itemTags_;
    std::map<std::string, std::vector<std::string>> patternTags_;
    void fail(const std::string& why, RemoteHandler* h);
    void sendClientInformation(int configurationOrPlay);
    [[nodiscard]] Bytes clientInformation() const;
    Bytes informationSent_;
    void startEncryption(Reader& r, RemoteHandler& h);   // the server asks for encryption (online mode): tell the platform vendor, then answer
    void finishEncryption(RemoteHandler& h);              // the platform vendor has answered: send the key and turn the encryption on
    void sendChatSession();                               // the key that signs chat is told to the server

    const BlockRegistry& registry_;
    Connection connection_;
    Phase phase_ = Phase::Connecting;
    std::string closeReason_;
    std::string username_;
    // What the configuration and the play have alike (the login the first of them too).
    void answerCookie(Reader& r, int packet);
    void storeCookie(Reader& r);
    void readTransfer(Reader& r, RemoteHandler& h);
    void readLinks(Reader& r);
    std::map<std::string, Bytes> cookies_;
    bool transferred_ = false;
    std::vector<std::pair<std::string, NbtTag>> dialogs_;  // in the order of their numbers
    std::map<std::string, std::vector<std::string>> dialogTags_;
    std::vector<ServerLink> links_;
    std::string serverBrand_;
    Uuid selfId_{};
    int selfEntity_ = -1;
    int playerType_ = -1;  // the entity type number of a player
    int itemType_ = -1;    // and of an item
    std::map<int, std::string> mobTypes_;
    std::map<std::string, std::vector<std::string>> registryNames_;  // the mobs' variants, in the order of their numbers
    std::map<int, std::pair<float, float>> projectilePhysics_;
    std::vector<PaintingVariantInfo> paintingVariants_;
    std::vector<std::string> enchantments_, worldClocks_, jukeboxSongs_;
    RegistryNames names_;
    std::function<std::uint8_t(const std::string&)> biomeIndex_;
    std::shared_ptr<const std::vector<std::uint8_t>> biomes_;  // by the server's number
    std::vector<ChatDecoration> chatTypes_;                    // the same
    std::map<int, std::vector<int>> passengers_;
    int vehicle_ = -1;
    int controlledEntity_ = -1;
    std::map<int, RemoteItem> items_;
    ComponentIds componentIds_;
    SkinFetcher skins_;
    std::map<Uuid, SkinInfo> skinInfos_;
    std::set<Uuid> skinsWanted_;
    Account account_;
    LoginKeys loginKeys_;  // agreed on with the server, sent when the session server has taken the join
    std::future<std::string> joinResult_;  // "" when the session server took the join, else why not
    struct KeysResult {
        bool ok = false;
        ChatKeys keys;
        std::string error;
    };
    std::future<KeysResult> keysResult_;
    ChatKeys chatKeys_;
    bool haveChatKeys_ = false, chatSessionSent_ = false;
    Uuid chatSessionId_{};
    int chatIndex_ = 0;  // the number of the next signed message in the chain
    ServerCommands commands_;  // the server's command tree: which arguments of a command are messages that must be signed
    LastSeenTracker lastSeen_;  // the signed messages of others that were seen (every message of ours says which)
    std::map<int, int> containerStates_;  // the state of each menu as the server last said it (a click must carry it)
    std::vector<std::string> soundNames_;
    int sequence_ = 0;
    int positionReminder_ = 0;
    MoveState last_;
    bool lastOnGround_ = false, lastHorizontal_ = false;
    std::map<int, RemotePlayer> players_;
    std::map<Uuid, TabEntry> tab_;
    std::map<std::string, TeamInfo> teams_;
    std::vector<Waypoint> waypoints_;
    std::unordered_map<int, ParticleData> particleKinds_;
    std::vector<std::array<int, 3>> dimensionTypes_;  // each dimension type's min_y, height and has_skylight, in the order of their numbers (registry_data)
    int firstSection_ = 0, sectionCount_ = kSectionCount;  // where the current dimension's chunk sections go in a Chunk, and how many it sends
    bool skylight_ = true;                                      // and whether it has a sky
    struct BeaconInbox {  // the beacons and the block entities with data found in chunks as they were unpacked, on any thread: told to the handler by pump
        std::mutex mutex;
        std::vector<std::array<int, 3>> found;
        struct Entity {
            int x, y, z;
            int kind;
            NbtTag data;
        };
        std::vector<Entity> entities;
    };
    std::shared_ptr<BeaconInbox> beacons_ = std::make_shared<BeaconInbox>();
    void tellBeacons(RemoteHandler& h);
    void useDimensionType(int type);
    std::string dimension_;                      // the dimension the player is in (its name), to tell a respawn that changes the world from one that does not
    void clearWorld(RemoteHandler& h);           // everything of the old world that was followed
    bool skipDataValue(int serializer, Reader& r);  // skipEntityDataValue and the kinds that need the tables of this connection
    mutable std::unordered_map<std::string, const TeamInfo*> memberIndex_;
    mutable bool memberIndexDirty_ = true;
    StyledText tabHeader_, tabFooter_;
    bool chunkBatchOpen_ = false;
};

}  // namespace falcon::net
