#pragma once

#include "falcon/world/dimensions.hpp"
#include "falcon/world/attributes.hpp"
#include <chrono>
#include <future>

#include "falcon/assets/resource_manager.hpp"
#include "falcon/game/command_data.hpp"
#include "falcon/game/advancements.hpp"
#include "falcon/game/block_predictions.hpp"
#include "falcon/game/chat.hpp"
#include "falcon/game/combat_log.hpp"
#include "falcon/game/control_hints.hpp"
#include "falcon/game/command_tree.hpp"
#include "falcon/game/hud_extras.hpp"
#include "falcon/game/now_playing_toast.hpp"
#include "falcon/game/scoreboard.hpp"
#include "falcon/world/nether_decoration.hpp"  // DragonRespawnClock
#include "falcon/game/screen_services.hpp"
#include "falcon/game/hotbar_hud.hpp"
#include "falcon/game/mining.hpp"
#include "falcon/game/survival_hud.hpp"
#include "falcon/net/multiplayer_client.hpp"
#include "falcon/game/world_sounds.hpp"
#include "falcon/platform/system_info.hpp"
#include "falcon/game/remote_menu.hpp"
#include "falcon/render/particles.hpp"
#include "falcon/render/mob_renderer.hpp"
#include "falcon/render/player_body.hpp"
#include "falcon/world/boat.hpp"
#include "falcon/world/block_containers.hpp"
#include "falcon/world/block_entity_anim.hpp"
#include "falcon/world/experience_orb.hpp"
#include "falcon/world/weather.hpp"
#include "falcon/world/effects.hpp"
#include "falcon/world/world_border.hpp"
#include "falcon/world/portal_shape.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/platform/window.hpp"
#include "falcon/render/block_icons.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/block_entity_quads.hpp"
#include "falcon/world/maps.hpp"
#include "falcon/render/hand_renderer.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/render/player_preview.hpp"
#include "falcon/render/world_renderer.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/level_info.hpp"
#include "falcon/world/player.hpp"
#include "falcon/world/inventory.hpp"
#include "falcon/world/menu.hpp"
#include "falcon/world/fluids.hpp"
#include "falcon/world/raycast.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/world/block_behaviours.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/redstone.hpp"
#include "falcon/world/block_support.hpp"
#include "falcon/world/block_tags.hpp"
#include "falcon/world/loot.hpp"
#include "falcon/world/sculk_spread.hpp"
#include "falcon/world/villager_trades.hpp"
#include "falcon/world/game_entities.hpp"
#include "falcon/world/game_world.hpp"
#include "falcon/world/world_pipeline.hpp"
#include "falcon/game/subtitle_overlay.hpp"
#include "falcon/util/first_use.hpp"
#include "falcon/util/random_seed.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <deque>
#include <set>
#include <filesystem>
#include <memory>
#include <mutex>
#include <atomic>
#include <optional>
#include <random>
#include <string>
#include <vector>

namespace falcon {
struct RecipeCollection;
struct Ingredient;
enum class RecipeBookType : std::uint8_t;

// A world being played: the level and its renderer, the player, what they are looking at, the inventory (the hotbar is its
// first nine slots), and the HUD. The main loop calls update() and renderWorld() every frame while a world is open, and the in-game screen
// draws the HUD and passes keys and clicks in.
//
// This is a first, small singleplayer: a generated world (Superflat, or this client's own simple hills; see
// TerrainGenerator) to walk, fly and swim in, with blocks to break and place, an inventory and the E screens. There are no
// mobs, light levels or day and night. The world is saved when it is left (see save()). The player is simulated in game ticks, 20 a
// second (see Player); between ticks the camera shows the interpolated position. A paused game does not tick.
class GameSession {
    friend struct CommandRunner;

public:
    // What a world needs that takes seconds to read and touches no GPU (the blocks' shapes, the generator, its features and structures): prepare()
    // makes it on any thread, so the screen goes on drawing while it is made (Client::run). An empty one: the constructor makes it itself.
    struct Prepared {
        std::shared_ptr<const BlockRegistry> registry;
        std::shared_ptr<WorldPipeline> pipeline;
        std::shared_ptr<const worldgen::OverworldGenerator> overworld;
        // What the session reads of the game's data that needs no picture and no session (18 s of a frozen loading screen on a New 3DS).
        struct Rules {
            std::shared_ptr<const AdvancementTree> advancements;
            WaterFogTable waterFogs;
            std::shared_ptr<const BlockSupport> support;
            std::shared_ptr<const BlockBehaviours> behaviours;
            std::shared_ptr<const daycycle::Timeline> timeline;
            std::unique_ptr<BlockTags> blockTags;
            std::unique_ptr<MiningRules> mining;  // (of those tags)
            std::shared_ptr<const CommandTree> commands;
            std::string supportError, behaviourError, timelineError, commandError;
        };
        std::optional<Rules> rules;
    };
    [[nodiscard]] static Prepared prepare(const ScreenServices& services, const ResourceManager& resources, const LevelInfo& info);
    // How far prepare() is, on the loading bar: its share (kPrepareShare) and what it is at. The chunks have the rest of the bar.
    static constexpr float kPrepareShare = 0.3f;
    [[nodiscard]] static std::pair<float, const char*> prepareProgress();
    GameSession(ScreenServices& services, const ResourceManager& resources, Window& window, const LevelInfo& info, Prepared prepared = {});
    // Leaving the world (quitting to the title, closing the window) saves it.
    ~GameSession();

    [[nodiscard]] const LevelInfo& info() const { return info_; }
    // The spawn area is loaded and the player can move. Like the game's LevelLoadTracker this waits for the chunks around the
    // spawn AND for the section the player stands in to be on the GPU, and gives up waiting after 30 seconds (so the loading
    // screen can never stay for good).
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] float progress() const { return progress_; }
    // For screenshots of the loading screen: keeps it up for at least this many seconds.
    void setMinLoadSeconds(double seconds) { minLoadSeconds_ = seconds; }

    // Once a frame, before drawing. `active`: the player is steering (no menu is open). `keepTicking`: a menu is open that does not
    // stop the game (the inventory: in singleplayer the world goes on, the player only cannot steer).
    void update(double dt, bool active, int framebufferWidth, int framebufferHeight, bool keepTicking = false);
    void renderWorld(int framebufferWidth, int framebufferHeight);
    // The crosshair, hotbar, the survival bars (hearts, food, experience) and the (F3) debug screen.
    void renderHud(GuiGraphics& graphics, int guiWidth, int guiHeight, bool chatFocused = false);
    // What the second screen shows while playing (game_session_panel.cpp), drawn there when it is not as it was, or `fresh`; whether it was.
    bool renderTouchPanel(GuiGraphics& graphics, double millis, bool fresh);
    // Splitscreen: the second player opened a screen, or asks for one by a key (E 69, C 67, Escape 256; else 0). What follows is about their things
    // until play goes on.
    [[nodiscard]] int consumeSecondKey();
    // The recipe toast (top right). Drawn over every screen by the client, so it runs on the time, not the HUD's pass.
    void renderToasts(GuiGraphics& graphics, int guiWidth, double nowMillis);
    // The game's "Loading terrain..." screen (LevelLoadingScreen), drawn instead of the HUD until ready(): the blurred panorama,
    // the text, a progress bar and a map of the chunks around the spawn.
    void renderLoading(GuiGraphics& graphics, int guiWidth, int guiHeight, float deltaTicks);

    // The chat log and history. The chat screen draws it focused and adds to it; the HUD draws it faded.
    [[nodiscard]] ChatComponent& chat() { return chat_; }
    // Handles a line the player typed into the chat: remembers it, then shows it (a "/..." is treated as a command).
    void chatInput(const std::string& text);
    // Plays on a server instead of in a world of this computer (the server must not check accounts: online-mode=false). False and `error` when it cannot be reached.
    // `cookies`: come from another server that sent the player here, with these.
    bool connectRemote(const std::string& host, int port, const std::string& username, std::string& error, std::optional<std::map<std::string, net::Bytes>> cookies = std::nullopt);
    [[nodiscard]] bool isRemote() const { return remote_ != nullptr; }
    // The container a server opened (a chest, a furnace ...): the menu, its title, and whether it is open. The main loop opens the window when consumeContainerOpen() says so, and
    // closes it when the server does (consumeContainerClose()).
    [[nodiscard]] RemoteMenu* remoteMenu() { return remoteMenu_.get(); }
    [[nodiscard]] const std::string& remoteMenuTitle() const { return remoteMenuTitle_; }
    // "Sharpness III" for the enchantment with this number in the server's registry and this level (what an enchanting table's clue says).
    [[nodiscard]] std::string enchantmentName(int id, int level) const;
    // The inventory key while riding a tamed one of the horse family opens its window instead (LocalPlayer.sendOpenInventory); true if it did.
    bool openMountInventory();
    [[nodiscard]] bool consumeContainerOpen() { return std::exchange(containerOpenRequested_, false); }
    [[nodiscard]] bool consumeContainerClose() { return std::exchange(containerCloseRequested_, false); }
    // Gui's title, subtitle and action bar (TitleCommand, a server's overlay messages), in colour-code text: shown on the HUD with their fades.
    void setTitle(const std::string& text, bool subtitle);
    void setTitleTimes(int fadeIn, int stay, int fadeOut);
    void clearTitles(bool reset);
    void setActionBar(const std::string& text);
    // The creative menu's Saved Hotbars tab: nine rows of nine.
    [[nodiscard]] std::vector<ItemStack> savedHotbarItems();
    void inventoryOpened() { tutorialInventory_ = true; }  // (a hint waits for it)
    // A sign's editor to open (a sign just put down, or a right click on one): the main loop opens SignEditScreen, whose Done calls setSignText.
    struct SignEditRequest {
        std::array<int, 3> pos{};
        bool front = true;
        SignSideText text;
        bool hanging = false;
        std::string wood;
        bool wall = false;
    };
    [[nodiscard]] std::shared_ptr<const nlohmann::json> consumeDialog() { return std::exchange(dialog_, nullptr); }  // (/dialog show)
    [[nodiscard]] std::string componentText(const nlohmann::json& component);  // as legacy text, translated
    [[nodiscard]] bool consumeDialogClear() { return std::exchange(dialogClosed_, false); }
    [[nodiscard]] std::shared_ptr<const nlohmann::json> dialogNamed(const std::string& id);
    [[nodiscard]] std::vector<std::string> dialogsNamed(const std::string& idOrTag);  // a tag's dialogs, by id
    [[nodiscard]] std::optional<SignEditRequest> consumeSignEdit() { return std::exchange(signEdit_, std::nullopt); }
    // A command, structure or jigsaw block clicked by a game master: the main loop opens MasterBlockScreen, whose Done calls setMasterBlock.
    struct MasterBlockRequest {
        std::array<int, 3> pos{};
        StorageKind kind = StorageKind::None;
        NbtTag data;
        std::string block;
        bool conditional = false;
    };
    [[nodiscard]] std::optional<MasterBlockRequest> consumeMasterEdit() { return std::exchange(masterEdit_, std::nullopt); }
    void setMasterBlock(const std::array<int, 3>& pos, const NbtTag& data, const std::string& block, bool conditional, const std::string& action);
    // A lectern with a book right clicked: the main loop opens LecternScreen on it. Its pages and the page it is on, turning the page (a 2-tick
    // redstone pulse; the new page is returned), and Take Book (the book goes to the player, the page back to 0).
    struct LecternRequest {
        std::array<int, 3> pos{};
    };
    [[nodiscard]] std::optional<LecternRequest> consumeLectern() { return std::exchange(lectern_, std::nullopt); }
    void closeLectern();  // (the reader closed: a server is told)
    // A server's code of conduct, to be accepted before it lets the player in.
    [[nodiscard]] std::optional<std::string> consumeConduct() { return std::exchange(conduct_, std::nullopt); }
    // The resource packs a server offers and takes off again, in order (taken by the client loop, which owns them), and what is told of them.
    struct PackEvent {
        std::optional<ServerPackOffer> offer;  // or else one to take off:
        std::optional<PackId> gone;            // (nothing: all)
    };
    [[nodiscard]] std::vector<PackEvent> takePackEvents() { return std::exchange(packEvents_, {}); }
    void answerPack(const PackId& id, PackAnswer answer) { if (remote_) remote_->answerPack(id, answer); }
    void resourcesReloaded();  // other resource packs are on: the world is shown with them
    void makeRoomForPacks();   // (a console) others are about to be read: what is read again after them anyway is let go
    void finishPackChange();   // each frame: the steps of it that found no memory are tried again, once a second
    std::string loadingNote;   // on the loading screen in place of its own words, when there is something to say
    void acceptConduct() { if (remote_) remote_->acceptCodeOfConduct(); }
    // The statistics and advancements are the server's: asked for as their screens open. The revision goes up when an answer came.
    void askStats() { if (remote_) remote_->sendRequestStats(); }
    [[nodiscard]] int statsRevision() const { return statsRevision_; }
    void tellAdvancementTab(const std::string& id) { if (remote_) remote_->sendAdvancementsTab(id); }  // ("": the screen closed)
    [[nodiscard]] std::optional<std::string> consumeAdvancementTab() { return std::exchange(advancementTab_, std::nullopt); }  // the tab the server picks
    void toastAdvancement(const AdvancementDef& d);
    [[nodiscard]] std::vector<std::string> lecternText(const std::array<int, 3>& pos);
    [[nodiscard]] int lecternPage(const std::array<int, 3>& pos);
    int turnLecternPage(const std::array<int, 3>& pos, int delta);
    void takeLecternBook(const std::array<int, 3>& pos);
    // A writable book's editor to open (a right click on the air with one in the hand): BookEditScreen, whose Done calls finishBook.
    struct BookEditRequest {
        std::vector<std::string> pages;
    };
    [[nodiscard]] std::optional<BookEditRequest> consumeBookEdit() { return std::exchange(bookEdit_, std::nullopt); }
    // A written book to read (LecternScreen without Take Book): its pages.
    [[nodiscard]] std::optional<std::vector<std::string>> consumeBookRead() { return std::exchange(bookRead_, std::nullopt); }
    bool openWritableBook();  // the book in the hand opens: its editor, or its reader when it is written
    void finishBook(std::vector<std::string> pages, const std::optional<std::string>& title);
    void editSign(int x, int y, int z, bool front);  // its editor opens (a server says so)
    void setSignText(const std::array<int, 3>& pos, bool front, const std::array<std::string, 4>& lines);
    // An item frame hung in a world played here (game_session_frames.cpp): the cell it is in, the Face it looks out of, what it holds.
    struct LocalFrame {
        std::array<int, 3> pos{};
        int face = 0;
        bool glow = false;
        ItemStack item;
        int rotation = 0;
        int dimension = 0;
        bool invisible = false, fixed = false;  // ItemFrame.Invisible, .Fixed (only by command: nobody turns it or takes it down)
        NbtTag origin{};                        // out of the game's own files: the rest of it (world/game_entities.hpp)
    };
    // A painting hung in a world played here: the cell it was put against, the Face it looks out of, its picture and size in blocks.
    struct LocalPainting {
        std::array<int, 3> pos{};
        int face = 0;
        std::string asset = "kebab";
        int width = 1, height = 1;
        int dimension = 0;
        std::string variant{};  // when it is not the picture's name
        NbtTag origin{};
    };
    // A filled map's data and picture (null when it has none), for the windows that show maps.
    [[nodiscard]] const MapData* mapDataOf(const ItemStack& stack) const;
    [[nodiscard]] const Texture2D* mapPicture(const ItemStack& stack) { return mapTexture(stack); }
    // MapId.addToTooltip: a map item's id, locked and scale lines (translated), for the item tooltips.
    [[nodiscard]] std::vector<std::string> mapTooltipLines(const ItemStack& stack) const;
    [[nodiscard]] bool sleeping() const { return seat_ == 0 && sleepTicks_ >= 0; }
    void leaveBed() { if (sleepTicks_ >= 0) wakeUp(); }  // the sleep screen's Leave Bed button
    // The server sent the player on to another ("host:port"), with what it asked to be kept for that one; "" for not.
    [[nodiscard]] const std::string& transferTo() const { return transferTo_; }
    [[nodiscard]] std::map<std::string, net::Bytes> takeCookies() const { return remote_ ? remote_->cookies() : std::map<std::string, net::Bytes>(); }
    // What a dialog's button tells the server; the links the server gives, as buttons of a dialog; and what the pause menu or the quick actions key show of its dialogs (a tag), or null.
    void customClick(const std::string& id, const NbtTag* payload) { if (remote_) remote_->sendCustomClick(id, payload); }
    [[nodiscard]] nlohmann::json serverLinkButtons() const;
    [[nodiscard]] std::shared_ptr<const nlohmann::json> dialogForMenu(const std::string& tag);
    [[nodiscard]] const std::string& remoteLost() const { return remoteLost_; }  // why the server connection ended, "" while it lasts
    // The game's commands (null when its command list is missing), and what the argument parsers and the suggestions need to know.
    [[nodiscard]] const CommandTree* commandTree() const { return commands_.get(); }
    [[nodiscard]] CommandContext commandContext() const;
    [[nodiscard]] std::vector<std::string> readRegistryNames(const std::string& registry) const;
    [[nodiscard]] bool gameRuleOn(const std::string& rule) const;
    void addChatMessage(const std::string& text);
    void addChatMessage(StyledText text, bool fromPlayer = false);
    // A data pack's chat type ("chat", "say_command" ...) for a line; "" without one.
    [[nodiscard]] std::string packChat(const char* type, const std::string& sender, const std::string& content, const std::string& target = {}) const;
    // The Social Interactions screen's: the players whose chat is hidden while this is played (their names, for a server that sends chat as its own words).
    std::map<net::Uuid, std::string> hiddenPlayers_;
    [[nodiscard]] const net::MultiplayerClient* server() const { return remote_.get(); }

    // Input events the in-game screen passes on (a key was pressed, with the GLFW modifier bits; a mouse button; the wheel turned).
    void onKey(int glfwKey, int mods = 0);
    // A key was let go (the debug key F3 shows or hides the debug screen when it is let go without a chord, as in the game).
    void onKeyReleased(int glfwKey);
    void onMouseButton(int glfwButton);
    void onScroll(double dy);
    // Whether a key press is the one bound to a key mapping name ("key.inventory").
    [[nodiscard]] bool keyIs(const char* action, int glfwKey) const;

    // For tests and the benchmark: put the player somewhere and make them fly (nothing falls).
    void teleport(double x, double y, double z, float yaw, float pitch);
    // Flies a fixed path for `seconds` and measures; benchmarkDone() turns true when it has finished.
    void startBenchmark(double seconds);
    [[nodiscard]] bool benchmarkDone() const { return benchmark_.done; }
    // Frame time numbers of the benchmark as lines of text (also what --bench prints).
    [[nodiscard]] std::vector<std::string> benchmarkReport() const;
    void setDebugVisible(bool visible) { showDebug_ = visible; }
    // F1 ("Toggle GUI"): hides the crosshair and hotbar.
    void toggleHud() { hudHidden_ = !hudHidden_; }
    [[nodiscard]] bool hudHidden() const { return hudHidden_; }
    void noteCpuMillis(double ms) {
        cpuMillis_ = cpuMillis_ == 0.0 ? ms : cpuMillis_ * 0.95 + ms * 0.05;
        if (benchmark_.running) benchmark_.cpu.push_back(static_cast<float>(ms));
    }

    [[nodiscard]] Player& player() { return player_; }
    [[nodiscard]] WorldRenderer& renderer() { return renderer_; }
    [[nodiscard]] const std::optional<BlockHit>& target() const { return target_; }

    // ---- items ----
    [[nodiscard]] Inventory& inventory() { return inventory_; }
    [[nodiscard]] InventoryMenu& inventoryMenu() { return *inventoryMenu_; }
    [[nodiscard]] ItemIcons& itemIcons() { return itemIcons_; }
    // The player in the inventory screens (the game's extractEntityInInventoryFollowsMouse): the player model in the box (x0, y0)-(x1, y1) of the
    // GUI, turned towards the mouse. `scale` is GUI units per block (30 in the survival inventory, 20 in the creative one).
    // The effects the player has, in boxes from (left, top) down, no further than `right` and `bottom`.
    void drawInventoryEffects(GuiGraphics& g, int left, int top, int right, int bottom);
    void drawPlayerPreview(GuiGraphics& g, int x0, int y0, int x1, int y1, float scale, float mouseX, float mouseY);
    bool chatOpen = false;  // the chat's screen is (or its keyboard): the HUD shows the whole log, the console look's nothing else
    // The smithing table's armour stand, wearing (or holding) what is made.
    void drawSmithingStand(GuiGraphics& g, int x0, int y0, int x1, int y1, const ItemStack& result);
    [[nodiscard]] double ageTicks() const { return playerAgeTicks_ + partialTick_; }
    // HorseInventoryScreen: the mount whose window is open, in the box (26, 18)-(78, 70), scale 17, following the mouse.
    // On a server the saddle and what it wears are the window's own slots.
    void drawMountPreview(GuiGraphics& g, int x0, int y0, int x1, int y1, float mouseX, float mouseY, const ItemStack& saddle, const ItemStack& body);
    [[nodiscard]] int selectedSlot() const { return inventory_.selected; }
    // Creative mode: infinite materials, flying, the creative inventory screen.
    [[nodiscard]] bool creative() const { return info_.gameType == 1; }
    // The game mode: 0 survival, 1 creative, 2 adventure, 3 spectator; and the one before it (-1 until it has changed).
    [[nodiscard]] int gameType() const { return info_.gameType; }
    [[nodiscard]] int previousGameType() const { return previousGameType_; }
    // One line on what the game is doing (the world, the dimension, where the player is, how it draws): for the log and the crash report. Reads only; safe from a crash handler.
    [[nodiscard]] std::string describe() const;
    // Survival and adventure show hearts, food and the experience bar (Hud: gameMode.canHurtPlayer / hasExperience); creative and spectator do not.
    [[nodiscard]] bool survivalBars() const { return info_.gameType == 0 || info_.gameType == 2; }
    // What the bars show (nothing changes health, food or experience yet, see Vitals); `--vitals` sets it for screenshots.
    void setVitals(const Vitals& vitals) { vitals_ = vitals; }
    [[nodiscard]] const Vitals& vitals() const { return vitals_; }
    // Whether the game mode may be changed from here (the reference game.canSwitchGameMode plus the /gamemode permission): the world has cheats
    // on (Create New World: Allow Cheats).
    [[nodiscard]] bool canSwitchGameMode() const { return ready_ && info_.allowCommands; }

    // ---- the pause menu's World Options, Statistics and Advancements screens ----
    [[nodiscard]] int difficulty() const { return difficulty_; }  // 0 peaceful .. 3 hard
    void setDifficulty(int level) { difficulty_ = level < 0 ? 0 : level > 3 ? 3 : level; }
    [[nodiscard]] bool allowCommands() const { return info_.allowCommands; }
    void setAllowCommands(bool on) { info_.allowCommands = on; }
    [[nodiscard]] std::string gameRuleValue(const std::string& rule) const;     // what /gamerule says: the value set, or the default
    void setGameRule(const std::string& rule, const std::string& value);        // /gamerule without the chat line
    [[nodiscard]] static const std::map<std::string, std::string>& knownGameRules();  // every game rule with the value a new world has
    // Statistics, by the game's own names ("custom/jump", "mined/stone", "killed/zombie", ...): distances in centimetres, times in ticks, damage in tenths of a heart.
    void addStat(const std::string& key, std::int64_t amount = 1) { if (seat_ == 0) stats_[key] += amount; }  // (they are the first player's)
    void countDropped(const ItemStack& stack);  // thrown away by the player (not scattered by dying)
    void countOpened(RemoteMenuKind kind, StorageKind storage, const std::array<int, 3>* at);  // a block's window opened
    [[nodiscard]] std::int64_t stat(const std::string& key) const {
        const auto it = stats_.find(key);
        return it == stats_.end() ? 0 : it->second;
    }
    [[nodiscard]] const std::map<std::string, std::int64_t>& stats() const { return stats_; }
    // Advancements: the ids ("story/mine_stone") of the ones that are done. A grant says whether it is new, and tells the chat.
    bool grantAdvancement(const std::string& id);
    [[nodiscard]] const AdvancementTree* advancementTree() const { return advancementTree_.get(); }
    [[nodiscard]] bool hasAdvancement(const std::string& id) const { return advancements_.count(id) != 0; }
    // The recipe is unlocked (a server's recipes are all listed: its own unlocks are not kept here).
    [[nodiscard]] bool recipeUnlocked(const std::string& id) const { return remote_ ? serverRecipes_.empty() || knownRecipes_.count(id) != 0 : recipes_.count(id) != 0; }
    [[nodiscard]] std::size_t knownRecipeCount() const { return remote_ ? serverRecipes_.size() + knownRecipes_.size() : recipes_.size(); }
    // The book of a server: its recipes in collections (a recipe's id is its number), one placed in a window's grid, one looked at (it is new no
    // more), and what the server says a placed one lacks (once).
    [[nodiscard]] std::vector<RecipeCollection> serverRecipeCollections(RecipeBookType book) const;
    [[nodiscard]] std::size_t serverRecipeCount() const { return serverRecipes_.size(); }
    void placeServerRecipe(int container, const std::string& id, bool all);
    [[nodiscard]] Ingredient serverIngredient(const std::vector<std::string>& cell) const;
    [[nodiscard]] std::optional<net::RecipeDisplayInfo> takeGhostRecipe(int container) {
        if (!ghostRecipe_ || ghostRecipe_->first != container) return std::nullopt;
        return std::exchange(ghostRecipe_, std::nullopt)->second;
    }
    [[nodiscard]] bool recipeSeen(const std::string& id);  // the book shows this recipe: true if it is new (said once)
    void unlockRecipes();  // what the held items open, now (also when the crafting screen opens)
    // The recipe books (RecipeBookType 0-3): open or not and "show craftable only" (saved with the player; bit `book` open, bit 4 + `book` filtering).
    [[nodiscard]] bool recipeBookOpen(int book) const { return (recipeBook_ >> book & 1) != 0; }
    [[nodiscard]] bool recipeBookFiltering(int book) const { return (recipeBook_ >> (4 + book) & 1) != 0; }
    void setRecipeBookOpen(int book, bool on) { recipeBook_ = on ? recipeBook_ | 1 << book : recipeBook_ & ~(1 << book), tellRecipeBook(book); }
    void setRecipeBookFiltering(int book, bool on) { recipeBook_ = on ? recipeBook_ | 16 << book : recipeBook_ & ~(16 << book), tellRecipeBook(book); }
    void tellRecipeBook(int book) const { if (remote_) remote_->sendRecipeBookSettings(book, recipeBookOpen(book), recipeBookFiltering(book)); }
    [[nodiscard]] bool filteringCraftable() const { return recipeBookFiltering(0); }
    void setFilteringCraftable(bool on) { setRecipeBookFiltering(0, on); }
    [[nodiscard]] const std::set<std::string>& advancements() const { return advancements_; }
    // The game mode switcher and F3 + N ask for a mode: it changes if the world allows it. setGameType() changes it unconditionally.
    void requestGameType(int gameType);
    void setGameType(int gameType);
    // True once after F3 + F4 asked for the game mode switcher: the in-game screen opens it.
    [[nodiscard]] bool consumeGameModeSwitcherRequest() {
        const bool asked = switcherRequested_;
        switcherRequested_ = false;
        return asked;
    }
    [[nodiscard]] bool advancedTooltips() const { return advancedTooltips_; }
    // Puts "diamond_pickaxe" or "apple:5" (an item and a count) into the inventory (--give). False if the item does not exist.
    bool giveItem(const std::string& spec);
    // Everything thrown out of a menu or with Q (or lost at death) becomes an item in the world; this counts them.
    [[nodiscard]] int droppedCount() const { return droppedCount_; }
    // The items lying in the world.
    [[nodiscard]] ItemEntities& itemEntities() { return itemEntities_; }
    // The mobs of this world (null on a server: its mobs are the server's).
    [[nodiscard]] Mobs* mobSim() { return mobSim_.get(); }
    // The dimension the player is in: 0 the Overworld, 1 the Nether, 2 the End.
    [[nodiscard]] int dimension() const { return dimension_; }
    // Goes to another dimension: its chunks are made behind the loading screen and the player is put at (x, y, z) -- or, with `portal`, at the portal that is near there (one is made if
    // there is none).
    void travelTo(int dimension, double x, double y, double z, bool portal);
    // How purple the screen is from standing in a portal, 0 to 1 (between two ticks: the tick before, then this one).
    [[nodiscard]] float portalOverlay(float partial) const { return portalOverlayO_ + (portalOverlay_ - portalOverlayO_) * partial; }
    // The time of day in ticks (0 sunrise, 6000 noon, 12000 sunset, 18000 midnight) and how many ticks the world has run; /time changes the first. `freeze` stops the clock (--time).
    [[nodiscard]] long long dayTime() const { return dayTime_; }
    [[nodiscard]] long long gameTime() const { return gameTime_; }
    void setDayTime(long long ticks, bool freeze = false) {
        dayTime_ = ticks;
        if (freeze) timeFrozen_ = true;
    }
    // Player.drop: puts a stack in the world at the player's hands, thrown the way they look (or, for what is lost at death, scattered at random).
    void dropFromPlayer(const ItemStack& stack, bool scatter = false);

    // ---- health ----
    // LivingEntity.hurt for the player: false if it counted for nothing (creative, spectator, dead, or a hit weaker than the one just taken).
    // Within the half second after a hit only a stronger one counts, and only for the difference; `bypassCooldown` is for the void.
    // `bypassArmor`: fall damage and the like ignore what is worn (the damage types that bypass armor); the rest is cut by CombatRules.getDamageAfterAbsorb.
    // What hurts the player, for the protection enchantments (the damage type's tags: is_fall, is_fire, is_explosion, is_projectile;
    // the void goes through them all).
    enum class DamageKind : std::uint8_t { Generic, Fall, Fire, Explosion, Projectile, Void };
    bool hurt(float amount, bool bypassCooldown = false, bool bypassArmor = false, DamageKind kind = DamageKind::Generic, const char* cause = nullptr);
    // What the last death was of ("Ty was pricked to death"), for the chat and the death screen.
    [[nodiscard]] const std::string& deathMessage() const { return deathMessage_; }
    [[nodiscard]] bool gameRule(const std::string& rule) const { return gameRuleOn(rule); }
    // What the armor in the four armor slots adds up to (the armor bar) and its toughness.
    const AttributeBonuses& equipment();  // what the items worn and held add to the attributes
    [[nodiscard]] float armorPoints();
    [[nodiscard]] float armorToughness();
    [[nodiscard]] bool dead() const { return dead_; }
    // True once after the player died: the game shows the death screen.
    [[nodiscard]] bool consumeDeathRequest() {
        if (seat_ != 0) return false;  // (the second player's window is up: when it has closed)
        const bool asked = deathRequested_;
        deathRequested_ = false;
        return asked;
    }
    // True once the player has won: the end poem and credits are shown (the first time out of the End, or when a server says so).
    [[nodiscard]] bool consumeCreditsRequest() { return std::exchange(creditsRequested_, false); }
    // They have run out or been skipped: a server is told to put the player back in the world.
    void creditsSeen();
    // Back at the spawn with full health (the death screen's Respawn).
    void respawn();

    // ---- saving ----
    // Writes the player, the items lying about and every changed block to <world>/falcon_save.dat. Only worlds Falcon made are saved (a world made by
    // the reference game is not ours to write into), and not from test runs (a pinned camera, --capture, --bench) unless FALCON_SAVE=1. Also done every five minutes.
    // False when the world should have been saved and could not be.
    // `aside`: written on another thread from a copy, for the save every five minutes (it stopped a 3DS for 3.4 s); true then means it was begun.
    struct SavedPart {  // a dimension's part of a save
        const char* name;
        std::filesystem::path file;
        WorldSave save;
        std::shared_ptr<WorldEdits> edits;
        int dimension = 0;
    };
    bool save(bool aside = false, std::vector<SavedPart>* kept = nullptr);  // (`kept`: gets what was saved)
    // A world of the game's own: called now and then, 0 to 1, while its changes go into the game's files as the session ends.
    std::function<void(float)> onWritingBack;
    void endOpenBatches() { renderer_.endOpenBatches(); }  // (see WorldRenderer)
    void setSavingEnabled(bool enabled) { savingEnabled_ = enabled; }
    [[nodiscard]] bool savingEnabled() const { return savingEnabled_; }
    // Where this world's picture goes; empty for a world that is not saved here (a server's, one only visited).
    [[nodiscard]] std::filesystem::path iconPath() const { return savingEnabled_ && !remote_ && info_.madeByFalcon ? savePath_.parent_path() / "icon.png" : std::filesystem::path(); }
    [[nodiscard]] const WorldEdits& edits() const { return *edits_; }

    // ---- F5: the camera ----
    // 0 first person, 1 from behind (the player's back), 2 from the front (looking back at the player's face).
    [[nodiscard]] int perspective() const { return perspective_; }
    // The Wii Remote's free crosshair is on (control_schemes.hpp freeAim, first person only): drawn where it points, aimed through.
    [[nodiscard]] bool aimsFree() const;
    void setPerspective(int perspective) { perspective_ = ((perspective % 3) + 3) % 3; }
    // The game's pick block for a block state: the held slot or a free hotbar slot takes its item (creative) or the stack
    // that holds it is brought to the hotbar (survival).
    void pickBlock(Block block);
    // Changes a block the way the player does: it is redrawn at once, and the water round it starts to flow, or to dry up, as it should.
    bool setBlock(int x, int y, int z, Block block);
    // BonusChestFeature: on a new world's first play, once the spawn chunk is in, a chest of starting things on the ground in it, torches round it.
    void placeBonusChest();
    // game_session_growth.cpp: a sapling's tree from the game's features (TreeGrower); bone meal on a block (true when it took it).
    bool growTree(int x, int y, int z);
    bool useBoneMeal(int x, int y, int z);
    bool harvestBlock(int x, int y, int z, int face);  // berries picked, a pumpkin carved
    const std::string& flowerFeatureOf(std::string_view biome);
    std::map<std::string, std::string> flowerFeatures_;  // biome -> the configured flower its grass grows with bone meal
    // game_session_weather.cpp
    enum class Precipitation { None, Rain, Snow };
    [[nodiscard]] int precipitationHeight(int x, int z) const;
    [[nodiscard]] Precipitation precipitationAt(int x, int y, int z) const;
    [[nodiscard]] bool isRainingAt(int x, int y, int z) const;
    void tickWeather();
    void tickWeatherEffects();
    std::vector<std::string> strikeLightning(int x, int y, int z, bool harmless = false);  // (harmless: LightningBolt.visualOnly, a skeleton horse trap's)
    bool growWaterPlants(int x, int y, int z, int face);  // BoneMealItem.growWaterPlant: seagrass, and coral in a warm ocean, round a water cell
    [[nodiscard]] std::array<int, 3> lightningTarget(int x, int z);
    void cleanCopper(int x, int y, int z);
    void applyWeatherToSky(daycycle::Sky& sky) const;
    Weather weather_;
    WorldBorder border_;
    Scoreboard scoreboard_;  // /scoreboard (kept in falcon_save.dat beside the weather)
    bool insideBorder_ = true;  // the player was inside the border last tick
    void tickBorder();
    TickQueue blockTicks_;
    // game_session_containers.cpp: hoppers (HopperBlockEntity) and droppers/dispensers (DispenserBlock.dispenseFrom).
    void tickHoppers();
    bool hopperInsert(const std::array<int, 3>& to, int fromFace, ItemStack& one);
    void setBookshelfSlot(int x, int y, int z, int slot, bool occupied);  // the slot_N_occupied state, which the model shows
    // HopperBlockEntity.suckInItems: one item from the container at `above` (a block, else a chest or hopper minecart in that cell), else
    // the items lying in `catchBox` (all of `above` null: only those). True when something was taken.
    bool hopperSuck(const std::array<int, 3>* above, const Aabb& catchBox, SimpleContainer& into);
    void openCartMenu(int mobId);  // a chest or hopper minecart's window (AbstractMinecartContainer.interact)
    void openHorseMenu(int mobId);  // a tamed horse's, donkey's, mule's, llama's or camel's window (HorseInventoryMenu)
    int openCartId_ = 0;           // the minecart whose window is open (0: none)
    void dispenseFrom(int x, int y, int z);
    // DispenseItemBehavior.bootStrap: what a dispenser does with the item it gives (shoots, pours, lights, shears ...); 0 not special, 1 done,
    // 2 failed (the fail click).
    int dispenseSpecial(int x, int y, int z, int facing, ItemStack& slot);
    std::map<std::array<int, 3>, int> hopperCooldown_;  // the scheduled block ticks of the physics and the redstone, in the game's order (world/tick_queue.hpp)
    int skyFlash_ = 0;
    daycycle::EndFlash endFlash_;  // the End's flashes, and the ticks until the sound of one that started (it comes 30 ticks after the light)
    int endFlashSoundIn_ = 0;
    int rainSoundTime_ = 0;
    struct Bolt {
        double x, y, z;
        int life;
        std::uint64_t seed;
    };
    std::vector<Bolt> bolts_;
    std::vector<Particles::WeatherColumn> weatherColumns_;
    // The natural spawns of a biome by category, read from its file once (game_session_growth.cpp).
    const std::vector<MobSpawnChoice>* biomeSpawns(const char* category, int x, int y, int z);
    std::map<std::string, std::map<std::string, std::vector<MobSpawnChoice>>> biomeSpawns_;
    // A file of the game's data; on a New 3DS read beside the game, null until it is there (the card kept a tick waiting for 2 s, 2026-12-25).
    std::optional<nlohmann::json> dataFileSoon(const std::string& folder, const std::string& id);  // data/<ns>/<folder>/<path>.json
    FirstUse<nlohmann::json> filesComing_;

public:
    // The background music where the player is (the environment attribute minecraft:audio/background_music: the dimension's, or the
    // biome's in its place; its creative or underwater track when that applies). Empty sound: none known.
    struct BackgroundMusic {
        std::string sound;  // "music.overworld.desert"
        int minDelay = 12000, maxDelay = 24000;
        bool replaceCurrent = false;
    };
    [[nodiscard]] BackgroundMusic backgroundMusic();

private:
    unsigned packSteps_ = 0;  // resourcesReloaded: a bit for each step still to do, and when they are tried next
    std::chrono::steady_clock::time_point packStepsAt_{}, oldModelsAt_{};
    const nlohmann::json& placeAttribute(const char* name);
    std::array<int, 4> biomeHereAt_{0, 1 << 30, 0, 0};  // the block and dimension biomeHere_ is of (a search of the climate, asked for at every tick)
    std::string biomeHere_;
    void tickAmbience();
    float moodiness_ = 0.0f;
    struct AmbientLoop {
        std::string event;
        std::uint64_t voice = 0;
        int fade = 0;  // ticks of fade, 0..40
    };
    std::vector<AmbientLoop> ambientLoops_;
    void tickAmbientLoop(std::vector<std::string> loops);
    // The loops that follow a speed: the rush of air of a glide, the rumble of the carts (ElytraOnPlayer-, RidingMinecart-, MinecartSoundInstance).
    struct MovingLoop {
        int id = 0;  // the cart's mob; -1 the glide, -2 the cart ridden
        const char* event = "";
        SoundSource source = SoundSource::Neutral;
        float volume = 0.0f, pitch = 1.0f, pan = 0.0f;
        std::uint64_t voice = 0;
        bool wanted = true;
    };
    std::vector<MovingLoop> movingLoops_;
    int glideTicks_ = 0;
    void tickMovingLoops();
    // How far to the right of the way the player faces a place is: -1 (left) to 1.
    [[nodiscard]] float panTo(double x, double z) const;
    [[nodiscard]] float behindMe(double x, double z) const;  // 0 before the player or beside, 1 straight behind
    bool wasUnderwaterAmbience_ = false;
    int underwaterAdditionDelay_ = 0;
    // game_session_effects.cpp: the player's status effects (LivingEntity.tickEffects and the effects' own ticks)
    StatusEffects effects_;
    float absorption_ = 0.0f;  // the absorption effect's extra hearts (yellow)
    void addEffect(const StatusEffect& e, float scale = 1.0f);  // (scale: an instant effect's share, from a splash)
    // ThrownSplashPotion.applySplash on the player: the potion's effects scaled by the distance from (x, y, z).
    void splashPotion(const std::string& potion, double x, double y, double z, bool direct, bool lingering);
    // The potion's effects on the player: lasting ones for `durationScale` of their time (kept only past `minTicks`), instant ones by `instantScale`.
    void applyPotionScaled(const std::string& potion, double durationScale, double instantScale, int minTicks);
    void tickEffects();
    void applyConsumeEffects(const std::string& itemName);
    void applyPotion(const ItemStack& stack);
    void renderEffects(GuiGraphics& g, int guiWidth);
    std::map<std::string, nlohmann::json> musicAttributes_;  // "biome:ns:desert" / "dimension:overworld" -> the attribute (null: none)
    // The containers the world generation gave a loot table: the chunk makers (worker threads) post them, the tick fills each once its
    // chunk is in, if the block there is still a container and nothing is stored for it yet (a chest opened or emptied keeps what it has).
    struct LootInbox {
        std::mutex mutex;
        std::vector<std::pair<int, worldgen::ChunkExtras::Loot>> items;  // (dimension, container)
        struct Taken {  // what the blocks of a chunk of the game's own hold
            int dimension;
            ChunkPos chunk;
            BlockStorages blocks;
            std::vector<worldgen::ChunkExtras::Loot> loot;
            bool blocksToo = false;       // (the chunk is the game's own; else only its entities are)
            GameEntities entities{};
        };
        GameEntityContext who;  // (for the workers, who read them)
        std::deque<Taken> taken;  // (not a vector: that would copy them to grow, which their storages cannot be)
    };
    [[nodiscard]] std::shared_ptr<GameChunks> gameChunksOf(int dimension, const worldgen::BiomeRegistry* biomes) const;  // null: not a world of the game's
    void takeOverGameBlocks();
    void takeOverGameEntities(ChunkPos chunk, GameEntities&& entities);
    [[nodiscard]] GameEntityContext entityContext() const;
    [[nodiscard]] std::map<int, MapData>::iterator mapAt(int id) const;  // (a map of the game's own is read when it is first asked for)
    [[nodiscard]] std::function<std::shared_ptr<Chunk>(int, int, worldgen::ChunkExtras&)> withLoot(int dimension, std::function<std::shared_ptr<Chunk>(int, int, worldgen::ChunkExtras&)> make);
    void fillGeneratedLoot(bool mayWait);

    // Villagers played here (game_session_villagers.cpp): their trades window, their job sites and restocking.
    void openTrades(int mobId);
    void selectTrade(int index);
    void updateTradeResult();
    void takeTrade();
    void closeTrades();
    void villagerWorks(Mob& m);
    void tickVillagers();
    // VillagerData set from outside (a structure's template, /summon): the offers of each level up to `level`.
    void setUpVillager(Mob& m, std::string profession, int level, const std::string& variant);
    // The nearest bed head (within 16 across, 4 up or down) no villager has claimed and no one lies in; the nearest bell.
    [[nodiscard]] std::optional<std::array<int, 3>> freeVillagerBed(int x, int y, int z) const;
    [[nodiscard]] std::optional<std::array<int, 3>> nearestVillageBlock(int x, int y, int z, const std::function<bool(int, int, int, Block)>& wanted) const;
    // PoiManager, much simplified: each chunk's beds, bells and job site blocks, listed the first time they are asked for (sections whose
    // palette has none are skipped) and listed again after one of them is placed or broken there.
    mutable std::map<std::pair<int, int>, std::vector<std::array<int, 3>>> poiIndex_;
    [[nodiscard]] bool isPoiBlock(Block b) const;
    [[nodiscard]] const std::vector<std::array<int, 3>>* poisInChunk(int cx, int cz) const;
    void spawnStructureEntity(const NbtTag& nbt, int x, int y, int z);
    std::unique_ptr<VillagerTrades> villagerTrades_;
    RandomSequences randomSequences_;  // the world's (random_sequences.dat), kept beside the weather
    void ensureVillagerTrades();
    SimpleContainer tradeSlots_{3};
    int bundleTicks_ = -1;  // a bundle held up and shaken out: ticks so far (-1: none)
    void tickBundle();
    long long crystalStepAt_ = -20;  // (the player's last step that rang an amethyst block: crystalStep)
    float crystalIntensity_ = 0.0f;
    int tradingWith_ = 0, selectedTrade_ = -1, tradeOffer_ = -1;
    long long villagerTicks_ = 0;
    // WanderingTraderSpawner: ticks to the next try (counted down in steps of 1200) and the chance of that try, in percent.
    int traderSpawnDelay_ = 24000, traderSpawnChance_ = 25, traderTickDelay_ = 1200;
    void tickWanderingTrader();
    void tickPhantoms();
    // Beds (game_session_sleep.cpp).
    [[nodiscard]] std::optional<std::array<int, 3>> bedHead(int x, int y, int z) const;
    bool useBed(int x, int y, int z);
    bool useRespawnAnchor(int x, int y, int z);
    void tickAnchorRespawn();  // (once the anchor's place has loaded after a death)
    void tickSleep(bool leave);
    void wakeUp();
    void breakStrawBed(const std::array<int, 3>& head);
    [[nodiscard]] std::array<double, 3> standUpBeside(const std::array<int, 3>& head) const;
    void drawSleepOverlay(GuiGraphics& g, int guiWidth, int guiHeight);
    int sleepTicks_ = -1;  // -1: not in bed
    // Riding a mob of this world (a horse, a pig): its id (0: none) and the keys for it.
    // Sculk sensors (game_session_sculk.cpp).
    // `frequency`: the game event's (VibrationSystem.getGameEventFrequency: a step 1, a projectile landing 2, a block broken 12, put 13);
    // `anger`: what it adds to a warden's (35, a projectile's 10); `byPlayer`: the player made it (a mob's own neither angers a warden nor sets
    // off a shrieker). Nothing is done while no sensor or warden is near (sculkEars_); else it is heard in tickSculk.
    struct Vibration {
        double x, y, z;
        int frequency, anger;
        bool byPlayer;
    };
    std::vector<Vibration> vibrations_;
    bool sculkEars_ = false;
    void vibration(double x, double y, double z, int frequency, int anger = 35, bool byPlayer = true);
    void soundVibration(const std::string& event, SoundSource source, float pitch, const std::array<double, 3>* at);
    void hearVibration(const Vibration& v);
    [[nodiscard]] bool dampensVibrations(Block b) const;  // #dampens_vibrations: wool in every shape
    std::map<std::array<int, 3>, int> sculkFrequency_;  // a sensor's last vibration's frequency (what a comparator reads)
    void tickSculk();
    // A catalyst at work (SculkCatalystBlockEntity): its charges, and the ticks its bloom still shows.
    struct Catalyst {
        std::array<int, 3> pos;
        int bloom = 0;
        std::vector<SculkCursor> cursors;
    };
    std::vector<Catalyst> catalysts_;
    [[nodiscard]] NbtTag catalystsToNbt() const;
    void catalystsFromNbt(const NbtTag& mobs);  // (kept with the dimension's mobs, as its redstone is)
    bool catalystTakes(int points, double x, double y, double z);
    void tickCatalysts();
    std::vector<std::array<int, 3>> sculkSensors_;
    struct SculkTimer {
        int x, y, z, ticks;
        int warning = 0;  // (a shrieker's: the warning the player got, answered when it goes quiet)
    };
    std::vector<SculkTimer> sculkTimers_;
    std::vector<std::array<int, 3>> shriekers_, creakingHearts_;
    void tickCreakingHearts();
    std::vector<SculkTimer> shriekTimers_;
    int warningLevel_ = 0, warningCooldown_ = 0, warningDecay_ = 0;  // WardenSpawnTracker
    void shriek(int x, int y, int z);
    void answerShriek(int x, int y, int z, int warning);
    std::map<std::array<int, 3>, long long> detectorsHit_;  // detector rails and the game tick a cart was last on them
    void tickDetectorRails();
    // The player's fishing hook (FishingHook): flying, caught in a mob, or bobbing in water waiting for a fish.
    struct FishingHook {
        double x = 0, y = 0, z = 0, xo = 0, yo = 0, zo = 0, vx = 0, vy = 0, vz = 0;
        enum class State : std::uint8_t { Flying, HookedInMob, Bobbing } state = State::Flying;
        int hookedMob = 0, life = 0, outOfWater = 0, nibble = 0, untilHooked = 0, untilLured = 0, lure = 0, luck = 0;
        float fishAngle = 0.0f;
        bool biting = false, openWater = true, onGround = false;
    };
    std::optional<FishingHook> hook_;
    int tridentTicks_ = -1;       // ticks a trident has been held back to throw (-1: not)
    int riptideTicks_ = 0;        // LivingEntity.autoSpinAttackTicks: a riptide launch hits the first mob it touches
    std::map<int, long long> spearStabbed_;  // the game tick each mob was last stabbed by a spear in use (the contact cooldown)
    int spearCharge_ = 0;         // ticks the use has been held with a spear in hand (a stab on held use needs the charge)
    bool tridentOffhand_ = false;
    int crossbowTicks_ = -1;      // ticks a crossbow has been charged (-1: not charging)
    bool crossbowOffhand_ = false;  // the charging crossbow is the off hand's
    bool bowOffhand_ = false;       // the bow being drawn is the off hand's
    int bowTicks_ = -1;  // ticks the bow has been drawn (-1: not drawing)
    void tickBow();
    void tickCrossbow();
    void tickTrident();
    void crackTurtleEgg(int chance);
    bool lightOre(int x, int y, int z);  // redstone ore touched: it glows
    void castHook();
    [[nodiscard]] int retrieveHook();  // the rod's wear
    void tickFishing();
    void catchingFish();
    [[nodiscard]] double waterHeight(int x, int y, int z) const;
    [[nodiscard]] bool openWaterAt(int x, int y, int z) const;
    [[nodiscard]] std::array<double, 3> rodTip(float partial);  // where the line leaves the rod (getPlayerHandPos)
    void fireCrossbow();
    // FireworkRocketEntity: a rocket set off at (x, y, z) moving (vx, vy, vz), its stars and flight from the stack; `angled` shot (no lift),
    // `attached` held by the gliding player. Its lifetime in ticks.
    int launchFirework(const ItemStack& rocket, double x, double y, double z, double vx, double vy, double vz, bool angled, bool attached, int owner = -1);
    void fireworkBurst(const Projectile& rocket);
    [[nodiscard]] int crossbowChargeTicks(const ItemStack& crossbow) const;
    void releaseBow();
    struct TargetReset {
        int x, y, z;
        long long at;
    };
    std::vector<TargetReset> targetResets_;  // target blocks lit by a shot and the tick they go dark, full composters and the tick they are ready (their scheduled ticks)
    void shotHitBlock(Projectile::Kind kind, int bx, int by, int bz, const std::array<double, 3>& from, const std::array<double, 3>& to, bool fastTrident, bool byPlayer);
    int mount_ = 0;
    float mountForward_ = 0.0f, mountStrafe_ = 0.0f;
    float mountJump_ = 0.0f;  // the jump bar released this tick (0 none)
    RidingJump ridingJump_;    // the jump bar while riding a saddled horse (LocalPlayer.jumpRidingScale)
    void drawMountBars(GuiGraphics& graphics, int guiWidth, int guiHeight);  // the mount's hearts and the jump bar (Hud.extractVehicleHealth, JumpableVehicleBarRenderer)
    [[nodiscard]] int heartRows() const;  // the player's own, ten a row, the golden ones with them
    [[nodiscard]] int underBars() const;
    [[nodiscard]] int mountHearts() const;  // the hearts of the mount (Hud.getVehicleMaxHearts; 0: none, the food bar shows)
    [[nodiscard]] bool jumpBarShown() const;
    void tickMount(const PlayerInput& input);
    void positionRider();
    void dismount();
    std::array<int, 3> sleepBed_{};
    std::optional<std::array<int, 3>> bedSpawn_;  // the respawn point a bed set (its head), or a respawn anchor
    bool anchorSpawn_ = false;                    // it is an anchor's (in the Nether)
    bool anchorDue_ = false;                      // dead with it: the player is on the way there
    bool anchorFree_ = false;  // (and it costs no charge)
    std::optional<std::array<int, 3>> lastDeath_;  // where the player last died (Player.lastDeathLocation: the recovery compass points there)
    int lastDeathDimension_ = 0;
    int remoteDimension_ = 0;  // on a server: the dimension the server put the player in (its number, see dimensionIndexOf; -1 another)
    int ticksSinceRest_ = 0, phantomTimer_ = 0;  // Stats.TIME_SINCE_REST (reset by sleeping and dying); PhantomSpawner.nextTick
    void stockWanderingTrader(Mob& t);

    static constexpr int kMinRenderDistance = 2;

private:
    [[nodiscard]] bool isDown(const char* action) const;
    [[nodiscard]] int renderDistance() const;
    [[nodiscard]] int shownDistance() const;
    void applyLook(bool active);
    // The keys held right now, as the game's KeyboardInput reads them once per tick.
    [[nodiscard]] PlayerInput sampleInput() const;
    // Runs the game ticks (20 a second) that `seconds` of real time are worth, at most 10 a frame like the game. `steering`:
    // the keys move the player; otherwise (a menu is open) the player only carries on with what they were doing.
    void tickPlayer(double seconds, bool steering);
    void tickWorldOnce(bool withPlayer);  // the world's part of a tick (`withPlayer`: with what the player's own tick does in between)
    void tickFrozen();                    // /tick freeze: what still goes on, the player's
    void tickCommands();                  // the data packs' functions (game_commands_more.cpp)
    void attributesChanged(int mob);
    void endSprint();
    double stopwatchClock();
    void followCamera(bool leave);        // /spectate
    void tickFovModifier();
    void pumpSkins();
    void openTestContainer();  // FALCON_TEST_CONTAINER=generic_9x3 (a test aid): a container with a few things in it, opened here  // skins that finished downloading become textures
    void drawFireOverlay(GuiGraphics& g, int guiWidth, int guiHeight);
    // The 20 ticks a second of the HUD (the fading name of the held item).
    void tickHud(double seconds);
    void renderTitles(GuiGraphics& graphics, int guiWidth, int guiHeight);
    std::string title_, subtitle_, actionBar_;
    int titleTime_ = 0, titleFadeIn_ = 10, titleStay_ = 70, titleFadeOut_ = 20, actionBarTime_ = 0;
    // ---- world sounds ----
    // Plays a sound of the world; `at` (a place in the world) makes it fade with the distance from the player's head (linear, over 16 blocks).
    // While one lives, what sounds at a block is the held item's doing (remoteCue's byHand).
    struct ByHand {
        explicit ByHand(bool& f) : flag(f) { flag = true; }
        ~ByHand() { flag = false; }
        ByHand(const ByHand&) = delete;
        bool& flag;
    };
    bool byHand_ = false;
    void playWorldSound(const std::string& event, SoundSource source, float volume, float pitch, const std::array<double, 3>* at = nullptr) { (void)startWorldSound(event, source, volume, pitch, at); }
    std::uint64_t startWorldSound(const std::string& event, SoundSource source, float volume, float pitch, const std::array<double, 3>* at);  // (the voice, 0 for none)
    [[nodiscard]] double soundReach(float volume, const std::array<double, 3>& at) const;  // how much of a sound from there is heard, 0 to 1
    // EntityBoundSoundInstance: a server's sound that goes where its entity goes, and ends with it.
    struct FollowingSound {
        std::uint64_t voice = 0;
        int entity = 0;
        float volume = 1.0f;
    };
    std::vector<FollowingSound> followingSounds_;
    [[nodiscard]] std::optional<std::array<double, 3>> serverEntityPlace(int entity) const;
    void tickFollowingSounds();
    // A sound of a block ("break", "place", "step", "fall") with the volume and pitch already worked out.
    void playBlockSound(Block block, const char* kind, SoundMix mix, SoundSource source, const std::array<double, 3>* at = nullptr);
    void footsteps(bool sneakKey);
    void landingBits(double x, double y, double z, double fell);
    void fallDamage(int damage);
    void splash(double vx, double vy, double vz);
    [[nodiscard]] float randomFloat() { return std::uniform_real_distribution<float>(0.0f, 1.0f)(rng_); }
    // ---- the player's body ----
    void tickBody();
    void loadSave();
    void writeIntoGame(std::vector<SavedPart>& parts);  // (the last thing a session does)
    void tickHealth();
    void tickBossDark();
    float bossDark_ = 0.0f, bossDarkO_ = 0.0f;  // BossHealthOverlay's darkening of the world: 0 none .. 1 (a Wither's bar is up)
    [[nodiscard]] const Mob* witherNear() const;  // the Wither whose bar is shown
    double levelUpAt_ = 0.0;                      // Player.lastLevelUpTime
    int poppedBubble_ = 0;                        // the air bubble that popped last
    void tickAir();  // drowning (LivingEntity.baseTick): the air under water, and the damage when it is gone
    void causeExhaustion(float amount);  // FoodData.addExhaustion (survival, singleplayer): the food bar goes down as the player does things
    void pickUpItems();
    void tickStatistics(bool jumped);     // the time, the distances and, every second, the advancements (game_session_player.cpp)
    void checkAdvancements();
    // ---- what the advancements ask about (game_session_advancements.cpp) ----
    void advancementEvent(const char* event, const std::string& subject = {});  // something happened that an advancement may ask for
    void advancementEvent(const char* event, AdvancementContext context);       // (with its facts; the player's own are added)
    [[nodiscard]] bool advancementWaits(std::string_view trigger);
    void evaluateAdvancements(const AdvancementContext& context);
    void tickAdvancements();
    void mobAdvancement(const char* event, const Mob& m, const std::string& subject, float amount);
    void playerFacts(AdvancementContext& c);
    void placeFacts(AdvancementContext& c, int x, int y, int z) const;
    void mobFacts(AdvancementContext& c, const Mob& m) const;
    void blowFacts(AdvancementContext& c, const std::string& path);
    [[nodiscard]] bool smokeUnder(int x, int y, int z) const;
    void usedOnBlock(const std::string& item, int x, int y, int z);
    void sneakPast();
    void openedLoot(BlockStorage& storage);
    void generatedLoot(const std::string& table);
    std::set<std::string, std::less<>> awaited_;  // the triggers some advancement waits for, worked out when advancements_ had awaitedAt_ entries
    std::size_t awaitedAt_ = static_cast<std::size_t>(-1);
    std::optional<std::array<double, 3>> fallFrom_, levitateFrom_, lavaRideFrom_, netherFrom_;  // where the player was as each began
    bool smashing_ = false;   // a mace's falling blow is landing
    int takenThrower_ = 0;    // who threw the item a mob took just now (ItemEntity::thrower)
    // ---- the blocks of a world played here that hold items or open a window (game_session_containers.cpp) ----
    bool useBlockContainer(int x, int y, int z);  // the right click on a crafting table, chest, furnace ...: opens its window (true if the block was one)
    void openLocalMenu(RemoteMenuKind kind, int rows, Container* storage, bool local, const std::string& title, StorageKind storageKind, const std::array<int, 3>* at);
    [[nodiscard]] int beaconLevels(int x, int y, int z) const;  // the pyramid under a beacon (0-4), 0 when its beam is blocked
    void tickBeacons();
    void tickGeyser(const std::array<int, 3>& pos);  // potent sulfur: its gas, its eruptions
    void tickConduits();
    struct BeaconSpot {
        std::array<int, 3> pos;
        std::vector<Particles::BeaconSegment> segments;  // (the beam's colours, Particles::beaconBeamSegments)
    };
    std::set<std::array<int, 3>> remoteBeacons_;  // on a server: the beacons and conduits the chunks and block updates showed (tickBeacons drops one whose block has gone)
    long long remoteTicks_ = 0;                   // on a server: the ticks that time the beams (the game time there is the server's, not counted here)
    std::vector<BeaconSpot> beaconBeams_;  // the beacons whose pyramid and sky make a beam (found every 80 ticks)
    void tickContainers();
    struct ConduitLife {
        int frames = 0;           // 16 or more: active
        long long nextShort = 0;  // the game tick of its next short sound
    };
    std::map<std::array<int, 3>, ConduitLife> conduits_;
    void conduitAmbience();
    void storageBlockReplaced(Block old, Block now, int x, int y, int z);
    // ---- signs and banners (game_session_signs.cpp) ----
    void blockEntityPlaced(const std::array<int, 3>& at, Block placed, const ItemStack& from);
    void blockEntityReplaced(Block old, Block now, int x, int y, int z);
    [[nodiscard]] std::string brokenBannerPatterns(int x, int y, int z);
    bool useSign(int x, int y, int z);
    // The patterns of a banner_pattern tag (data/minecraft/tags/banner_pattern/<tag>.json, nested tags flattened), without namespaces.
    [[nodiscard]] const std::vector<std::string>& bannerPatternTag(const std::string& tag);
    std::map<std::string, std::vector<std::string>> bannerPatternTags_;
    void blockExtras(int cx, int sy, int cz, std::vector<BlockExtra>& out);
    std::optional<SignEditRequest> signEdit_;
    // game_session_master.cpp: command, structure and jigsaw blocks
    std::optional<MasterBlockRequest> masterEdit_;
    [[nodiscard]] bool isMasterBlock(Block b) const;
    [[nodiscard]] bool canUseMasterBlocks() const;
    BlockStorage* masterData(int x, int y, int z);  // (null: no such block there)
    bool useMasterBlock(int x, int y, int z);
    bool commandConditionMet(int x, int y, int z);
    void masterPower(int x, int y, int z, bool power);
    void tickCommandBlock(int x, int y, int z);
    void runCommandBlocks(int x, int y, int z);
    bool performCommandBlock(int x, int y, int z);
    [[nodiscard]] const StructureSystem* structures() const;
    [[nodiscard]] std::string structureNameOf(const NbtTag& data) const;
    void setStructureMode(const std::array<int, 3>& pos, const std::string& mode);
    bool saveStructure(const std::array<int, 3>& pos, bool toFile);
    void loadStructure(const std::array<int, 3>& pos);
    void fillTemplate(const std::string& name, const std::array<int, 3>& at, int rotation, int mirror, bool entities);
    bool detectStructure(const std::array<int, 3>& pos);
    [[nodiscard]] std::vector<std::array<double, 6>> structureBoxes();
    std::optional<LecternRequest> lectern_;
    std::optional<BookEditRequest> bookEdit_;
    bool bookOffHand_ = false;  // the book being written is in the off hand
    std::optional<std::vector<std::string>> bookRead_;
    struct ServerLectern {  // the lectern a server opened: its window's number, the book and the page
        int container = 0;
        ItemStack book;
        int page = 0;
    };
    std::optional<ServerLectern> serverLectern_;
    std::optional<std::string> conduct_;
    std::vector<PackEvent> packEvents_;
    std::pair<std::string, bool> serverMount_;  // the kind of the mount whose window is open, and whether it has a chest
    int statsRevision_ = 0;
    // ---- item frames (game_session_frames.cpp) ----
    bool placeFrame();
    int pickFrame(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    void useFrame(int index);
    void hitFrame(int index);
    void tickFrames();
    void renderFrames(const std::array<double, 3>& camPos);
    // The item in a frame drawn as the item's own model (ItemFrameRenderer's item part), turned by its rotation; `seed` picks the compass's and clock's dial.
    void renderFramedItem(const std::array<double, 3>& camPos, const ItemStack& item, const std::array<double, 3>& middle, float yaw, float pitch, int rotation, int sky, int block, int seed);
    void renderShelves(const std::array<double, 3>& camPos);
    [[nodiscard]] NbtTag framesToNbt() const;
    void framesFromNbt(const NbtTag& list);  // (these are added to what hangs there)
    std::vector<LocalFrame> frames_;
    struct PaintingVariant {
        std::string id, asset;
        int width = 1, height = 1;
    };
    const std::vector<PaintingVariant>& paintingVariants();
    [[nodiscard]] std::optional<PaintingVariant> paintingVariant(const std::string& id) const;
    [[nodiscard]] bool paintingFits(const LocalPainting& p) const;
    bool placePainting();
    [[nodiscard]] int pickPainting(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance) const;
    void breakPainting(int index);
    void renderPaintings(const std::array<double, 3>& camPos);
    [[nodiscard]] NbtTag paintingsToNbt() const;
    void paintingsFromNbt(const NbtTag& list);
    std::vector<LocalPainting> paintings_;
    std::vector<PaintingVariant> paintingVariants_;
    bool paintingVariantsRead_ = false;
    // ---- maps (game_session_maps.cpp) ----
    void ensureMapColors();
    bool useEmptyMap();
    void tickMaps();
    const Texture2D* mapTexture(const ItemStack& stack, bool framed = false);
    bool useMapOnBanner(int x, int y, int z);
    [[nodiscard]] std::optional<MapBanner> bannerAt(const std::array<int, 3>& pos) const;
    // ExplorationMapFunction: `stack` becomes a map of the nearest structure the modifier names round exploreOrigin_; false if none.
    bool exploreMap(ItemStack& stack, const nlohmann::json& modifier);
    std::array<int, 3> exploreOrigin_{};
    // A chest's treasure map looks for its structure on another thread, and the chest waits for it (5.6 s of one tick on a New 3DS): with
    // mapsMayWait_ set, exploreMap says in mapWaits_ that it is not found yet, and the chest is rolled again from the same numbers.
    struct MapSearch {
        std::string of;
        std::future<std::optional<StructureSystem::Located>> found;
    };
    std::optional<MapSearch> mapSearch_;                                          // the one under way
    std::map<std::string, std::optional<StructureSystem::Located>> mapsFound_;  // what the chests waiting have asked for so far
    bool mapsMayWait_ = false, mapWaits_ = false;
    int mapsAsked_ = 0;  // in this roll
    std::map<std::array<int, 3>, std::mt19937> lootWaits_;  // the chests waiting for a map, and the numbers they are rolled from
    void finishLoot();   // now, whatever it takes: something is about to look into a chest
    static bool mapsAside();
    // The biome previews still to be painted on explorer maps: 128 x 128 biomes held one tick for ~0.5 s on the Wii, so a few rows are asked for a tick.
    struct MapPreview {
        int map = 0;
        std::vector<bool> wet;  // (row by row, as far as it got)
        std::future<std::vector<bool>> made;  // (mapsAside: all of it, on another thread)
    };
    std::atomic<bool> mapWorkStops_{false};
    std::vector<MapPreview> mapPreviews_;
    void paintMapPreviews(int points);  // asks for up to `points` more biomes, and paints each preview that is complete
    [[nodiscard]] NbtTag mapsToNbt() const;
    void mapsFromNbt(const NbtTag& tag);
    MapColors mapColors_;
    bool mapColorsTried_ = false;
    mutable std::map<int, MapData> maps_;
    mutable std::set<int> mapsMissing_;  // (looked for in the game's files, and not there)
    int nextMapId_ = 0;
    // The second screen's map and when that screen was last drawn (game_session_panel.cpp)
    void tickPanelMap();
    MapData panelMap_;
    bool panelMapMade_ = false;
    Texture2D panelTexture_;
    int panelTextureX_ = 0, panelTextureZ_ = 0;  // the middle of the map as the texture has it
    double panelMapAt_ = 0.0, panelDrawnAt_ = -1.0e9;
    std::uint64_t panelHotbar_ = 0, panelRest_ = 0;
    std::set<std::array<int, 3>> mapTargets_;  // the structures an explorer map leads to: dimension, x, z
    struct MapPicture {
        Texture2D texture;
        std::vector<MapDecoration> drawn;  // (the decorations drawn on it)
        bool stale = true;                 // its map's pixels changed since
    };
    std::map<int, MapPicture> mapPictures_;
    std::optional<std::pair<int, MapData>> pendingMap_;  // a cartography table's new map, kept once the result is taken
    ItemStack cartographyResult(const ItemStack& map, const ItemStack& additional);
    std::map<std::string, Image> mapSprites_;  // map/decorations/<asset> pictures, read when first drawn
    Image fontSheet_;                          // font/ascii.png, for the names drawn on maps
    std::optional<std::pair<std::array<int, 3>, NbtTag>> brokenBanner_;
    struct BrokenStorage {
        std::array<int, 3> at;
        std::string name, contents;  // its own name, and a shulker box's `container` component
    };
    std::optional<BrokenStorage> brokenStorage_;  // of the container broken last, for its drop
    void connectChest(int x, int y, int z);
    [[nodiscard]] std::optional<std::array<int, 3>> chestPartner(int x, int y, int z) const;  // the other half of a double chest
    // ---- block entities that move (game_session_containers.cpp): lids, the bell, the pot's wobble; their cells are left out of the chunk
    // mesh (blockExtras) and drawn each frame while they move ----
    struct BlockAnim {
        std::uint8_t kind = 0;  // 0 a lid, 1 a bell, 2 a pot, 3 an active conduit
        LidAnim lid;
        BellSwing bell;
        PotWobble pot;
    };
    std::map<std::array<int, 3>, BlockAnim> blockAnims_;
    BlockAnim& blockAnim(const std::array<int, 3>& pos, std::uint8_t kind);
    void containerOpened(const std::array<int, 3>& pos, StorageKind kind, bool open);
    void ringBell(int x, int y, int z, int direction);
    bool useBell(int x, int y, int z);
    bool useCake(int x, int y, int z);  // a cake or a candle cake is eaten from, a cake takes a candle, a lit candle is put out
    bool usePot(int x, int y, int z);  // a decorated pot, and a flower pot with or without its plant
    bool useCauldron(int x, int y, int z);
    // ComposterBlock: `item` (an item name) put in (a layer by its compostable chance, always on an empty one; full at 7, ready 20 ticks
    // later), or null: a ready one emptied (bone meal popped out). The level after, -1 if it is not a composter or will not take it.
    int compost(int x, int y, int z, const char* item);
    bool useComposter(int x, int y, int z);
    // JukeboxBlock.useItemOn / useWithoutItem: a music disc goes in and plays (its sound, "Now Playing"), a click takes it out; the song
    // stops at its length (jukebox_song length_in_seconds), its volume follows the player's distance (64 blocks).
    bool useJukebox(int x, int y, int z);
    // ChiseledBookShelfBlock.useItemOn and ShelfBlock.useItemOn: the slot under the crosshair gets the held item, or gives its own (a chiseled bookshelf takes only books).
    bool useSlotBlock(int x, int y, int z);
    bool isBookshelfBook(const ItemStack& stack);  // a stack the bookshelf_books tag lists
    // LecternBlock.useItemOn / useWithoutItem: a written or writable book goes on an empty lectern; a lectern with a book right clicked opens its reader (consumeLectern).
    bool useLectern(int x, int y, int z);
    void playDisc(const std::array<int, 3>& pos, const ItemStack& disc);
    void playSong(const std::array<int, 3>& pos, const std::string& song);
    // ---- what a server tells of its world (game_session_server.cpp) ----
    void setServerHandlers();
    void setServerBlockHandlers();
    void setServerHudHandlers();
    void setServerScreenHandlers();
    [[nodiscard]] std::array<double, 3> leadHand() const {  // where the player holds a lead: the right hand, a little below and in front of the eyes
        const auto eye = player_.eyePosition(partialTick_);
        const auto f = Look{player_.yaw, player_.pitch}.forward();
        return {eye[0] + f[0] * 0.5 - f[2] * 0.3, eye[1] - 0.5, eye[2] + f[2] * 0.5 + f[0] * 0.3};
    }
    void openServerMenu(RemoteMenuKind kind, int rows, int id, std::string title);
    void tickServerEffects();
    void serverParticle(const net::ParticleSpec& what, double x, double y, double z, double vx, double vy, double vz);
    void serverLevelEvent(int type, int x, int y, int z, int data);
    // On a server: the blocks the player changed that it has not answered yet, and whether what is being done now is the player's act.
    BlockPredictions predictions_;
    bool predicting_ = false;
    void predictBlock(int x, int y, int z);  // before a block is changed here
    void showServerBlock(int x, int y, int z, Block b);
    void forgetServerBlocks(int cx, int cz);  // what the blocks of a chunk held, as it goes or comes again
    struct CrackedBlock {
        std::array<int, 3> pos{};
        int stage = 0;
        long long until = 0;
    };
    // The recipe book a server keeps: what it unlocked, by its number. A click on one is told to it (ServerboundPlaceRecipePacket).
    std::map<int, net::RecipeBookEntry> serverRecipes_;
    std::shared_ptr<const StationRecipes> stationRecipes_;  // (the server's: see RemoteMenu::setOfServer)
    std::set<std::string> knownRecipes_;  // the ids of the game's own recipes that are among them
    std::optional<std::pair<int, net::RecipeDisplayInfo>> ghostRecipe_;
    std::map<int, CrackedBlock> crackedBlocks_;  // by who digs there (another player's cracks)
    std::map<int, std::string> serverSlots_;     // the scoreboard's display slots: 1 the sidebar, 3 to 18 the sidebar of a team's colour
    std::map<std::string, std::pair<long long, long long>> itemCooldowns_;  // a cooldown group -> the game times it began and ends
    std::map<std::string, double> serverAttributes_;  // the player's own, as the server works them out
    [[nodiscard]] std::pair<double, int> jukeboxSong(const std::string& song) const;
    // BrushItem.onUseTick / BrushableBlockEntity.brush: the use key held on suspicious sand or gravel with a brush strokes it every 10 ticks
    // (its dust and sound); the strokes show as `dusted` 1 to 3, the tenth turns it to sand or gravel and pops out its loot (the brush wears
    // 1); two seconds without a stroke and it settles back.
    void tickBrushing();
    struct Brushing {
        int strokes = 0;
        long long last = 0;
    };
    std::map<std::array<int, 3>, Brushing> brushing_;
    int brushTicks_ = 0;
    // The <kind>_variant registries (data/minecraft/<kind>_variant): each variant's pictures and spawn conditions, read once.
    struct MobVariant {
        std::string name, wild, tame, angry;  // the pictures ("chicken/chicken_warm"; a wolf's three)
        nlohmann::json conditions;
    };
    const std::vector<MobVariant>& mobVariants(const std::string& kind);
    std::string pickMobVariant(const std::string& kind, int x, int y, int z);
    std::vector<CubeKind> readCubeKinds();  // the sulfur_cube_archetype registry, with the world's data packs
    bool biomeInTag(const std::string& biome, const std::string& tag, int depth = 0, const std::string& registry = "biome");  // (or "structure")
    std::map<std::string, std::vector<MobVariant>> mobVariants_;
    std::map<std::string, std::vector<std::string>> biomeTags_;
    void stopJukebox(const std::array<int, 3>& pos);
    void tickJukeboxes();
    // 26.4.1's playlist: a single chest (#jukebox_containers) right on a jukebox (its `playlist_mode`) hands it its discs in turn.
    void updateJukeboxPlaylist(int x, int y, int z);
    void tickPlaylists();
    void popDisc(const std::array<int, 3>& pos);      // the disc jumps out (above the chest, in playlist mode)
    void emptyJukebox(const std::array<int, 3>& pos);  // its disc has been taken: the song stops, the state follows
    std::set<std::array<int, 3>> playlists_;           // the loaded jukeboxes in playlist mode
    struct PlayingJukebox {
        std::uint64_t voice = 0;
        long long ends = 0;
    };
    std::map<std::array<int, 3>, PlayingJukebox> jukeboxes_;
    // NoteBlock.useWithoutItem: a click tunes it a semitone up (25 notes round) and plays it when the block above is open.
    bool useNoteBlock(int x, int y, int z);  // the player's click: the held item composted, or a ready one emptied
    void tickBlockAnims();
    void renderBlockAnims(const std::array<double, 3>& cam);
    // BannerRenderer: the banners within 64 blocks, their flags waving (left out of the chunk mesh); FALCON_NO_BANNER_SWAY keeps them still in it.
    const bool bannerSway_ = std::getenv("FALCON_NO_BANNER_SWAY") == nullptr;
    void renderBanners(const std::array<double, 3>& cam);
    void addExperience(int points);
    void awardFurnaceExperience(BlockStorage& storage);
    void die();
    [[nodiscard]] std::uint32_t interfaceTint() const;
    void drawHotbar(GuiGraphics& graphics, int guiWidth, int guiHeight);
    // Hud.extractPlayerHealth and the experience bar: the hearts above the left of the hotbar, the food above the right, the experience strip between.
    void drawSurvivalBars(GuiGraphics& graphics, int guiWidth, int guiHeight);
    // The debug screen's two columns: the left one is the game (position, world, drawing), the right one the PC and what is looked at.
    void drawDebugScreen(GuiGraphics& graphics, int guiWidth);
    [[nodiscard]] std::vector<std::string> debugLinesRight() const;
    void refreshSystemLines();
    void collectDrop(Block broken, int x, int y, int z, const ItemStack& tool, bool correctTool);
    // A block taken out of the world by the player: the block goes, it sounds, and in survival it drops what its loot table says (and wears the tool).
    void breakBlockAt(int x, int y, int z, bool survival, bool byHand = true);  // (not by hand: /setblock and /fill ... destroy, which drop what it has)
    // Level.destroyBlock: a block that lost what held it breaks: particles, sound, what it drops (in creative too), its water left behind.
    void popOff(int x, int y, int z, Block b);
    [[nodiscard]] Block waterLeftBy(Block b) const;
    // The neighbours of every changed cell look whether they still stand (updateShape), and theirs in turn, once the change itself is done.
    void settleSupport();
    std::vector<std::array<int, 3>> supportPending_;
    int editDepth_ = 0;
    bool settling_ = false;
    [[nodiscard]] NbtTag redstoneToNbt() const;
    void redstoneFromNbt(const NbtTag* mobs);
    void digSurvival(double dt, bool fresh);   // MultiPlayerGameMode.startDestroyBlock / continueDestroyBlock; `fresh`: the button went down this frame
    void stopDigging(bool abort = true);  // (on a server an abort is told to it)
    void swingArm();                      // the hand swings (and on a server the arm swing is told to it)
    bool useOnServer(const std::array<double, 3>& eye, const std::array<double, 3>& look);  // a right click on a server, for one hand; true: put the block in it down here too
    [[nodiscard]] bool seesFluid(const std::array<double, 3>& eye, const std::array<double, 3>& look, bool source) const;
    bool useAnswered_ = false;            // that click was answered: the off hand's go isn't due
    void syncCreativeSlots();             // creative on a server: what the player took or put in the inventory is told to it
    void damageHeldTool(int amount);
    void runCommand(const std::string& text);  // a command typed in the chat, without its "/"
    void applyGameRule(const std::string& rule, const std::string& value);
    void tickBurning();
    void tickMobs();
    // ---- buckets and what the fluids do to each other (game_session_buckets.cpp)
    bool useBucket(const std::array<double, 3>& eye, const std::array<double, 3>& look);
    static bool isMobBucket(const std::string& item);  // a bucket with a fish, an axolotl or a tadpole in it
    void releaseFromBucket(const ItemStack& bucket, const std::array<int, 3>& put);
    bool pourCube(const ItemStack& bucket, double x, double y, double z);
    bool teleportDragonEgg(int x, int y, int z);  // DragonEggBlock.teleport: hit or used, it is somewhere near
    int bubbleColumnIn_ = 0;                      // BubbleColumnAmbientSoundHandler: the column the player was in last tick (1 up, 2 down)
    void fluidReact(int x, int y, int z);
    void fizzAt(int x, int y, int z);
    void absorbWater(int x, int y, int z);  // SpongeBlock.tryAbsorbWater: a sponge that is placed takes the water near it and turns wet
    void tickFluids();
    void holdForLoading();  // the loading screen until the chunks round the player are there (a teleport far away)
    // ---- the dimensions (game_session_dimensions.cpp) and the portals (game_session_portals.cpp)
    struct DimensionState {
        std::shared_ptr<const worldgen::OverworldGenerator> generator;
        std::shared_ptr<const Decorator> decorator;
        std::function<void(Chunk&, int, int, const worldgen::ChunkExtras&)> decorate;
        std::function<std::shared_ptr<Chunk>(int, int, worldgen::ChunkExtras&)> makeChunk;  // the finished chunk (null: generator + decoration)
        std::function<std::shared_ptr<Chunk>(int, int, worldgen::ChunkExtras&)> bareChunk;  // the same without the game's own chunks and the loot
        std::shared_ptr<GameChunks> game;  // a world of the game itself: its finished chunks, which come before makeChunk's own
        std::shared_ptr<WorldPipeline> pipeline;  // the game's features and structures (null: the old decoration); /locate and /place use it
        std::shared_ptr<WorldEdits> edits;
        NbtTag mobs, containers;
        std::vector<ItemEntity> items;
        bool visited = false;
        DimensionRules rules;
        bool present = true;  // (false: a pack dimension whose pack is not on; its files are left as they are)
        std::shared_ptr<const worldgen::BiomeRegistry> flatBiomes;  // a pack's flat dimension: its one biome
        worldgen::BiomeId flatBiome = 0;
    };
    struct Arrival {
        bool pending = false;
        int dimension = 0;
        bool portal = false;
        double x = 0.0, y = 0.0, z = 0.0;
    };
    // A trip under way behind the loading screen: the dimension's data is read on another thread (24 s of a frozen picture on a New 3DS).
    struct Trip {
        bool pending = false;
        int dimension = 0;
        bool portal = false;
        double x = 0.0, y = 0.0, z = 0.0;
        std::future<bool> ready;  // (last: it waits for its thread as it goes)
    };
    void bookTrip(int dimension, double x, double y, double z, bool portal);  // update() makes it
    bool prepareDimension(int dimension);
    void leaveForTrip();                                  // the world being left goes
    bool readForTrip(int dimension);                      // (any thread) what the next one needs; false when it cannot be had
    void arrive(int dimension, double x, double y, double z, bool portal, bool prepared);
    bool tripUnderWay();                                  // goes on with it; false when there is none
    void stashDimension();
    void completeArrival();
    [[nodiscard]] const worldgen::OverworldGenerator* activeGenerator() const;
    // The dimension whose sky and air are round the player (on a server `dimension_` stays 0 and the server says which it is; a data pack's own: the Overworld's).
    [[nodiscard]] int skyDimension() const { return remote_ ? std::max(0, remoteDimension_) : rules().sky; }  // (as which of the three it is drawn)
    // The biome at a place: the generator's, or on a server what its chunk says. Null (and "") when it is not known.
    [[nodiscard]] const worldgen::BiomeRegistry* biomes() const { return remote_ ? serverBiomes_.get() : activeGenerator() != nullptr ? &activeGenerator()->biomes() : dimension_ == 0 ? flatWorld_.registry.get() : dims_[static_cast<std::size_t>(dimension_)].flatBiomes.get(); }
    [[nodiscard]] worldgen::BiomeId madeBiomeAt(int x, int y, int z) const;  // as the world was made, without /fillbiome
    std::shared_ptr<const worldgen::BiomeRegistry> serverBiomes_;  // (a server's world has no generator here to ask)
    [[nodiscard]] const worldgen::BiomeInfo* biomeAt(int x, int y, int z) const;
    [[nodiscard]] std::string_view biomeNameAt(int x, int y, int z) const;
    [[nodiscard]] std::filesystem::path dimensionSavePath(int dimension) const;
    [[nodiscard]] daycycle::Sky dimensionSky(const Camera& cam) const;
    mutable std::array<float, 3> fogSmooth_{};  // the Nether's fog as it is now: it moves towards the fog of the biomes round the camera, it does not jump
    mutable bool fogSmoothSet_ = false;
    mutable std::chrono::steady_clock::time_point fogSmoothAt_;
    [[nodiscard]] bool isBlockNamed(Block b, const char* name) const;
    mutable std::optional<PortalShapes> portals_;
    [[nodiscard]] const PortalShapes& portals() const;
    [[nodiscard]] PortalShapes::BlockAt blockReader() const;
    [[nodiscard]] std::optional<std::array<int, 3>> closestPortal(const WorldEdits& edits, double x, double y, double z, int dimension) const;
    [[nodiscard]] std::array<double, 2> portalTarget(double x, double z, int dimension) const;
    [[nodiscard]] bool fireLightsPortal(int x, int y, int z) const;
    // The cell of such a block the player is in, if any (`from` to `to`: the part of the cell's height that counts).
    [[nodiscard]] std::optional<std::array<int, 3>> playerInsideBlock(const char* name, double from = 0.0, double to = 1.0) const;
    bool tryLightPortal(int x, int y, int z);
    void checkPortalsAround(int x, int y, int z);
    void tryActivateEndPortal(int x, int y, int z);
    std::optional<PortalShapes::Frame> createPortalAt(double x, double y, double z, int axis);
    void arriveByPortal();
    void placeEndPlatform();
    void liftOutOfBlocks();
    void spreadFromSpawn();
    bool spreadPending_ = true;  // a player new to the world: spread round the spawn once the spawn area is in (PlayerSpawnFinder)
    void returnFromEnd();
    void goToRespawnPoint(bool useCharge);
    void startDragonFight();
    [[nodiscard]] bool dragonBarFog() const;  // the dragon's boss bar is up (its BossEvent creates world fog)
    void makeExitPortal(bool active);
    bool placeEndCrystal(const BlockHit& hit);  // EndCrystalItem.useOn
    void tryRespawnDragon();                    // a crystal on each side of the exit portal brings the dragon back
    void tickDragonRespawn();
    void rebuildPendingSpikes(int now = -1);
    void drawPortalOverlay(GuiGraphics& g, int guiWidth, int guiHeight);
    void drawSpyglassOverlay(GuiGraphics& g, int guiWidth, int guiHeight);
    void drawBossBar(GuiGraphics& g, int guiWidth, int guiHeight);
    // CustomBossEvent (/bossbar): shown to the player when they are one of its players and it is visible; saved with the world.
    struct CustomBossbar {
        std::string id, name;  // "minecraft:x"; the name as legacy text
        std::string color = "white", style = "progress";
        int value = 0, max = 100;
        bool visible = true, player = false;
        int flags = 0;  // a server's: 1 darkens the sky, 2 the boss music, 4 fog
    };
    std::vector<CustomBossbar> bossbars_;
    void drawOneBossBar(GuiGraphics& g, int guiWidth, int y, const std::string& name, const std::string& color, const std::string& style, float progress);
    // `only`: just whether the skull or pumpkin a dispenser holds would complete one there (canSpawnMob, canSpawnGolem).
    bool checkWitherBuilt(int x, int y, int z, bool only = false);
    bool checkGolemBuilt(int x, int y, int z, bool only = false);
    bool useGolemStatue(int x, int y, int z);  // a copper golem statue clicked
    // Patrols and raids (game_session_raids.cpp).
    struct Raid {
        bool active = false;
        std::array<double, 3> center{};
        int omen = 1, wave = 0, waves = 0, cooldown = 0;
        int celebrate = 0;  // a lost raid: the raiders cheer for 30 seconds, then it is over (Raid.celebrationTicks)
        float total = 0.0f;
        std::vector<int> raiders;
    };
    Raid raid_;
    std::vector<std::string> playerTags_;
    CommandState cmd_;                 // what the commands have set (saved)
    DataPacks packs_;                  // the world's own data packs, read when first asked for
    bool packsRead_ = false, packsStale_ = false, loadedPacks_ = false, packsTick_ = false;
    int commandsRun_ = 0;              // function lines run this tick (max_command_sequence_length)
    friend struct CommandCache;
    std::shared_ptr<struct CommandCache> commandCache_;  // the lines and selectors already read (command_runner.hpp)
    std::ofstream* trace_ = nullptr;   // /debug function: where it writes
    int camera_ = 0;                   // the mob a spectator looks through (a click on it, /spectate; 0: none), on a server the entity it says
    // ---- the HUD's occasional parts (game_session_hud.cpp) ----
    struct LocatorDot {
        std::array<double, 3> at{};
        double distance = 0.0;
        std::optional<float> yaw;  // only the direction is known
        bool level = false;        // its height is not
        bool bowtie = false;
        std::uint32_t color = 0;
    };
    struct TutorialToast {
        Tutorial::Hint hint = Tutorial::Hint::None;
        double since = 0.0;  // when it began to slide in, or out
        bool leaving = false;
        float bar = 0.0f;
    };
    void remoteChat(const StyledText& text, const net::ChatSource& from);
    static std::string toLegacyText(const StyledText& text);
    void tellRemoteOptions();
    SavedHotbars& savedHotbars();
    void useSavedHotbar(int number, bool save);
    [[nodiscard]] std::string keyLabel(const char* action) const;
    void tickTutorial();
    void renderTutorial(GuiGraphics& g, int guiWidth, float y, double now);
    [[nodiscard]] std::vector<LocatorDot> locatorDots();
    void drawLocatorBar(GuiGraphics& g, const std::vector<LocatorDot>& dots, int guiWidth, int guiHeight);
    void openSpectatorMenu();
    void useSpectatorSlot(int slot);
    void drawSpectatorMenu(GuiGraphics& g, int guiWidth, int guiHeight);
    void drawPlayerFace(GuiGraphics& g, const net::Uuid& id, int x, int y, int size, std::uint32_t tint);
    SavedHotbars savedHotbars_;
    Tutorial tutorial_;
    TutorialToast tutorialToast_;
    std::array<float, 2> tutorialLook_{};
    bool tutorialStarted_ = false, tutorialInventory_ = false, tutorialDug_ = false;
    SpectatorMenu spectatorMenu_;
    float progressSeen_ = 0.0f;
    double progressAt_ = -1.0e9;  // when experience last came
    bool locatorShown_ = false;
    double openedAt_ = 0.0;
    std::shared_ptr<const nlohmann::json> dialog_;  // a dialog to show
    bool dialogClosed_ = false;
    NbtTag commandStorage_ = NbtTag::compound();  // the command storage: "ns:id" -> its compound (saved)
    std::map<std::string, std::int64_t> criteriaSeen_;  // a counting objective: the stat's value it last saw (what it adds is the rise)
    void tickCriteria();  // the player's command tags (/tag)
    int patrolTimer_ = 12000;
    bool groundNear(int x, int z, int spread, std::array<int, 3>& out);
    void tickPatrols();
    void tickCats();
    int catTimer_ = 1200;
    void tickSiege();
    struct { int left = 0, x = 0, z = 0; } siege_;  // a village siege: the zombies still to come, and where they gather
    void tickRaid();
    // How long the player has been within 128 blocks, in ticks, by dimension and 64 block square (ChunkAccess.getInhabitedTime; saved).
    // ponytail: a square of 4x4 chunks for each chunk, for the memory; past 2048 squares those under five minutes are forgotten.
    std::map<std::array<int, 3>, int> inhabited_;
    void tickInhabited();
    [[nodiscard]] NbtTag raidToNbt() const;
    void raidFromNbt(const NbtTag& t);
    bool drawRaidBar(GuiGraphics& g, int guiWidth, int y);
    // A structure's spawn_overrides by category: ("full" box?, the spawns), read the first time (biomeSpawns).
    std::map<std::string, std::map<std::string, std::pair<bool, std::vector<MobSpawnChoice>>>> structureSpawns_;
    // Trial spawners (game_session_trial.cpp).
    struct TrialSpawnerState {
        std::string config;  // "trial_chamber/breeze/normal"
        int phase = 0;       // 0 waiting, 1 active, 2 ejecting, 3 cooldown
        int spawned = 0, nextSpawn = 0;
        long long cooldownUntil = 0;
        std::vector<int> mobs;
        long long itemAt = 0;               // ominous: when the next item comes down
        std::vector<ItemStack> dispensing;  // ominous: what those are drawn from, each as often as its count
        std::string cagedMob;               // the mob turning in it while it waits or fights, and how far it has turned (degrees, now and a tick ago)
        bool cagedBaby = false;
        double spin = 0.0, spinO = 0.0;
        long long nextAt = 0;  // on a server: the game time its next mob comes at
    };
    struct OminousItem {  // OminousItemSpawner: an item in the air over a player or mob of an ominous trial, about to fall
        std::array<double, 3> at{};
        ItemStack stack;
        int age = 0, life = 0;
    };
    std::vector<OminousItem> ominousItems_;
    void tickOminousItems();
    void renderShownItems(const std::array<double, 3>& camPos);  // those, and what turns inside the vaults
    [[nodiscard]] NbtTag trialSpawnersToNbt() const;
    void trialSpawnersFromNbt(const NbtTag& list);
    std::map<std::array<int, 3>, TrialSpawnerState> trialSpawners_;
    void addTrialSpawner(int x, int y, int z, const std::string& config);
    void tickTrialSpawners();
    // Monster spawners, campfires cooking, and what hurts the player where they stand (game_session_spawners.cpp).
    void tickSpawners();
    void tickSpawner(const std::array<int, 3>& pos);
    void tickCampfire(const std::array<int, 3>& pos);
    bool setSpawnerMob(int x, int y, int z, const std::string& id);
    bool useCampfire(int x, int y, int z);
    [[nodiscard]] std::array<double, 2> campfirePlace(Block campfire, int i) const;
    void renderSpawners(const std::array<double, 3>& camPos);
    std::vector<std::array<int, 3>> nearSpawners_, nearCampfires_, nearGeysers_;
    long long nearBlocksAt_ = 0;  // when they are looked for again
    void findBlockEntities();
    void eachBlockIn(int cx, int cz, const std::function<bool(Block)>& wanted, const std::function<void(int, int, int, Block)>& found) const;
    std::set<std::array<int, 3>> lookedThrough_;  // chunks (dimension, x, z) findBlockEntities has seen
    void tickHazards();
    int frozenTicks_ = 0;
    bool useTotem();
    void drawTotem(GuiGraphics& g, int guiWidth, int guiHeight);
    void drawFrost(GuiGraphics& g, int guiWidth, int guiHeight);
    void drawVignette(GuiGraphics& g, int guiWidth, int guiHeight);
    void drawEyeOverlays(GuiGraphics& g, int guiWidth, int guiHeight);
    float vignette_ = 0.0f;
    static constexpr int kTotemTicks = 40;
    int totemTicks_ = 0;
    int ghostTicks_ = 0;  // the elder guardian's ghost before the eyes (ElderGuardianParticle), how long it still shows
    ItemStack totemShown_;
    void weaveCobwebs(double x, double y, double z);
    void refreshMaxHealth();  // 20, and 4 a level of health boost
    [[nodiscard]] int wornLevels(const char* enchantment);  // over the four pieces of armour
    void ignitePlayer(int ticks);
    void tellDeath();
    std::string deathMessage_;
    const char* hurtCause_ = "generic";  // the last hurt's damage type, by its message id ("death.attack.<id>")
    bool hurtByMob_ = false;             // (dealt by playerHurtBy_, not by the world)
    CombatLog combat_;
    std::string hurtWho_, hurtWith_;     // who dealt it, by name, and the named thing they held (they may be gone by the time it matters)
    void hurtFrom(int mob);              // remembers the mob a blow comes from
    std::string fellFrom_;               // what the player last climbed, until they stand on the ground
    int nausea_ = 0;                     // 0..150: how far the view's sway has come in
    // A sound the whole world hears (Level.globalLevelEvent), or with the game rule global_sound_events off only who is near.
    void globalSound(const std::string& event, SoundSource source, float volume, const std::array<double, 3>& at);
    bool useVault(int x, int y, int z);
    void tickVaults();
    struct VaultRules {
        std::string loot, shown, key;  // the tables it gives from and shows from, and the item that opens it
        double near = 4.0, far = 4.5;  // (how close a player wakes it, and how far off it shuts)
    };
    [[nodiscard]] VaultRules vaultRules(const std::array<int, 3>& pos, bool ominous);
    void tickServerVaults();
    struct OpenVault {  // one with a player at it, or giving out its reward
        int timer = 0;
        std::vector<ItemStack> items;  // still to come out
        ItemStack shown;               // what turns inside (VaultSharedData.displayItem)
        std::vector<net::Uuid> players;  // on a server: whom it is open to, and how far off they may be
        double range = 4.5;
    };
    std::map<std::array<int, 3>, OpenVault> vaults_;
    std::set<std::array<int, 3>> vaultsUsed_;  // those that have rewarded the player (saved)
    int vaultScan_ = 0;
    void tickPortal();
    void tickEndGateway();  // an end_gateway takes the player across (EndGatewayBlock.onEntityCollision, TheEndGatewayBlockEntity.getPortalPosition)
    void finishGatewayTrip();
    // What else goes through portals (mobs with their riders, carts, boats, items). Only the player's dimension is in memory, so it waits here
    // until the player is there and the place it comes out at is loaded; saved with the world.
    struct Traveller {
        enum Way : int { Portal, Platform, Spawn, Gateway } way = Portal;  // out of a nether portal near (x, y, z), on the End's platform, at the world's spawn, where the gateway at (x, y, z) leads
        int dimension = 0;
        double x = 0.0, y = 0.0, z = 0.0;
        ItemStack stack;  // an item, or
        int age = 0;
        NbtTag mobs;      // a mob and what rides it (Mobs::takeOut)
        bool mount = false;  // the player's mount: under them again as soon as they are there
        int axis = 0;        // of the portal it went in by, where in that it was, and its size
        PortalShapes::Place place;
        double width = 0.6, height = 1.8;
        std::array<double, 3> speed{};  // (an item's)
        bool turned = false;            // the portal it comes out of stands the other way
    };
    std::vector<Traveller> travellers_;
    bool mountComes_ = false;  // travelTo is a trip through a portal: what the player rides goes along
    void tickTravellers();
    void sendMount(int dimension);
    [[nodiscard]] std::optional<std::array<double, 3>> travellerPlace(Traveller& t);
    [[nodiscard]] NbtTag travellersToNbt() const;
    void travellersFromNbt(const NbtTag* list);
    [[nodiscard]] std::array<int, 3> tallestBlock(int x, int z, int reach, bool bedrockToo) const;
    void tickDragonFight();
    void placeGatewayAt(int x, int y, int z);  // EndGatewayFeature.place: the gateway between two bedrock caps, and its spawn sound
    void tickPendingGateway();                 // the dragon's gateway is made once the chunks of its footprint are in
    void spearStab();  // a spear in use stabs every mob along the view within reach, once per 10 ticks each (KineticWeapon.damageEntities)
    void spearLungeDash();  // a jab with a Lunge spear: the dash along the look, the exhaustion, a point of wear, the sound (post_piercing_attack)
    [[nodiscard]] float attackStrength(float partial);  // Player.getAttackStrengthScale: 0 just after a swing, 1 when the next blow is a full one
    [[nodiscard]] float attackDelay();                        // the ticks that takes with what is held
    void resetAttackStrength();                               // (a swing at the air, a dig let go of, another item in the hand)
    void drawAttackIndicator(GuiGraphics& g, int x, int y);   // under the crosshair whose middle is at (x, y)
    void attackMob(int id);  // the player hits a mob: the damage the held item and the attack cooldown give, the knockback, the sounds
    void mobHitsPlayer(float amount, double fromX, double fromZ, float knockback);
    int playerHurtBy_ = 0;          // the mob that last hurt the player (hurtFrom), and when (counts for 100 ticks: /execute on attacker)
    long long playerHurtAt_ = -1000;
    // ItemStack.hurtAndBreak for the player's own things: `amount` points of wear less Unbreaking's (l / (l + 1) a point for tools, 0.4 l / (l + 1)
    // for armour); a worn-out stack breaks with its sound.
    void wearItem(ItemStack& stack, int amount, bool armour);
    void damageArmor(float damage);
    std::vector<std::pair<int, float>> thorns_;  // Thorns hits owed to mobs that hit the player this tick (dealt once the mobs' tick is over)
    void renderLocalMobs(const std::array<double, 3>& camPos);
    void renderShadows(const Camera& cam);  // the round shadows under mobs, items, players (the Entity Shadows option)
    // How far off a thing whose box is `size` across on average is still drawn (Entity.shouldRenderAtSqrDistance, the Entity Distance option).
    [[nodiscard]] double entityReach(double size) const;
    // F3 + B and F3 + G: the lines the game's EntityHitboxDebugRenderer and ChunkBorderRenderer draw (game_session_debug.cpp).
    [[nodiscard]] std::vector<WorldRenderer::DebugLine> debugGizmos();
    bool debugChord(int key);  // the rest of the F3 chords (D, C, A, B, G, Q), with the chat feedback the game gives; true if the key was one (it is then not a key of the game as well)
    void debugMessage(const std::string& text);
    void tickTime();  // the clock: a tick of the day, unless the game rule advance_time is off
    void pumpRemote();
    // What LocalPlayer.sendChanges says each tick. A rider (`riding`) sends how it looks round and nothing of its position; one who steers a boat also sends the boat's place.
    void sendRemoteTick(const PlayerInput& input, bool riding = false, const BoatBody* steered = nullptr);
    std::array<double, 3> ghastMotion_{};  // the motion of a server's happy ghast this player flies
    // A server's saddled mount steered from here (a horse, a camel, a pig or strider on its stick): one mob of this machine's own, moved by the
    // same riding and physics as in a world of its own (Mobs::tickRidden), its place copied to the server's entity and told to the server.
    std::unique_ptr<Mobs> rideSim_;
    int rideSimMob_ = 0;
    // A tick of a player who sits in something the server tells of (ClientboundSetPassengersPacket): a boat this player is first to sit in is driven here with the game's own motion
    // (the server checks what is sent of it); anything else is where the server puts it. The rider is put on its seat either way.
    void tickRiding(const PlayerInput& input);
    [[nodiscard]] bool riding() const;
    void leaveVehicle();
    // Boat.clampRotation: a rider of a boat looks at most 105 degrees to either side of the way it points.
    void clampRiderYaw(float boatYaw);
    void renderRemotePlayers(const std::array<double, 3>& camPos);
    void dressRemoteMob(MobPose& mob, const std::string& kind, const net::RemotePlayer& p);
    void drawRemoteMob(MobPose& mob, const std::string& kind, const net::RemotePlayer& p, const std::array<double, 3>& camPos, int sky, int block, BodyHands* hands);
    void renderTestMobs(const std::array<double, 3>& camPos);
    // The player or mob (or boat) that the line from the eye along the look meets first within `maxDistance`, or -1 (its entity id): what a click hits.
    // The entity under the crosshair (its number or -1), and how far along the look the ray reaches it.
    [[nodiscard]] bool remoteBox(const net::RemotePlayer& p, Aabb& box) const;  // the box of a server's player, mob, boat or cart; false for anything else
    void pushedByRemotes();
    [[nodiscard]] int entityUnderCrosshair(const std::array<double, 3>& eye, const std::array<double, 3>& look, double maxDistance, double* distance = nullptr) const;
    // The look through the Wii Remote's crosshair while it is free (else the player's).
    [[nodiscard]] Look aimLook() const;
    // The code that targets, hits, uses and shoots reads the player's yaw and pitch: while one of these lives they are the crosshair's look.
    // A turn that code makes itself is kept.
    struct Aimed {
        Player& p;
        Look was, aim;
        Aimed(Player& player, Look at) : p(player), was{player.yaw, player.pitch}, aim(at) { p.yaw = aim.yaw, p.pitch = aim.pitch; }
        ~Aimed() { p.yaw = was.yaw + (p.yaw - aim.yaw), p.pitch = was.pitch + (p.pitch - aim.pitch); }
        Aimed(const Aimed&) = delete;
        Aimed& operator=(const Aimed&) = delete;
    };
    void drawNameTags(GuiGraphics& g, int guiWidth, int guiHeight, const Camera& cam);
    void drawPlayerList(GuiGraphics& g, int guiWidth);
    // A flint and steel or a fire charge used on a block (TNT goes off, a campfire or candle lights, else a fire starts next to it). True if it did something.
    bool useFireStarter(const std::string& item, const BlockHit& hit);
    // HoeItem / ShovelItem / AxeItem.useOn and HoneycombItem: till, flatten to a path, strip, scrape, wax off, wax on. True if it did.
    bool useToolOnBlock(const std::string& item, const BlockHit& hit);
    // The block `to` with the properties `from` has (a log stripped, copper waxed); none if there is no such block.
    [[nodiscard]] std::optional<Block> withSameProperties(Block from, const std::string& to) const;
    // HoneycombItem: the waxed form of a copper block, if it has one.
    [[nodiscard]] std::optional<Block> waxedForm(Block b) const;
    void interact(double dt, bool active);
    void interactPass(double dt, bool active);  // one hand's go (offhandPass_: the off-hand stack is in the hand slot)
    [[nodiscard]] Camera camera() const;
    void renderView(const Camera& cam, int framebufferWidth, int framebufferHeight);  // the world from one camera, into the viewport
    void moveSecondCamera();
    // ---- the second player (game_session_split.cpp) ----
    struct Seat;    // what belongs to one player, of the one who does not sit in the members now
    struct SeatOf;
    struct Seated {  // while it lives that player (0, 1) sits in the members; the one before them after
        GameSession& s;
        const int was;
        Seated(GameSession& session, int seat) : s(session), was(session.seat_) { if (s.seat_ != seat) s.changeSeats(); }
        ~Seated() { if (s.seat_ != was) s.changeSeats(); }
        Seated(const Seated&) = delete;
        Seated& operator=(const Seated&) = delete;
    };
    std::shared_ptr<Seat> other_;  // (null: no splitscreen)
    int seat_ = 0;
    bool joined_ = false;
    int secondKey_ = 0;
    static constexpr const char* kSecondName = "Player 2";
    bool secondOpened_ = false;
    bool secondOpening_ = false;  // their screen was asked for this frame: it opens in the next, which still counts as playing
    double secondGone_ = 0.0;  // seconds without their controller
    int secondDeadTicks_ = 0, secondDimension_ = 0;
    NbtTag second_;            // the save's, and theirs while they are away
    Matrix4f tagView_{};       // the player's view and projection of the last frame, for the name tags on their half
    void makeSecondSeat();
    void changeSeats();
    [[nodiscard]] const Player* otherPlayer() const;  // null with one player
    [[nodiscard]] bool otherDead() const;
    [[nodiscard]] int otherMount() const;  // the mob they ride (0: none)
    [[nodiscard]] std::array<int, 2> viewSize(int width, int height) const;  // of one player's part of the screen
    template <class F>
    void eachPlayer(const F& one) {  // `one` with each player in the members in turn (just once with one player)
        one();
        if (!joined_) return;
        const Seated other(*this, 1 - seat_);
        one();
    }
    [[nodiscard]] MobPlayer mobView();  // what the mobs know of the player who sits here
    [[nodiscard]] bool inPlayers(const Aabb& room) const;
    void placeBesideOther();
    void joinSecond();
    void leaveSecond();
    void pumpSecond(double dt, bool active);
    void tickSecond(const PlayerInput& input);
    void interactSecond(double dt, bool active);
    [[nodiscard]] NbtTag secondToNbt() const;
    void secondFromNbt(const NbtTag& t);
    [[nodiscard]] std::string seatName() const;    // the name of the player who sits here
    void freshBody();                              // full health and food, no effects (respawning)
    void tickPlayerOnce(const PlayerInput& input);  // the player's own part of a game tick
    void drawOwnBody(const std::array<double, 3>& camPos);  // the player seen from outside
    void drawHud(GuiGraphics& g, int guiWidth, int guiHeight, bool chatFocused);
    [[nodiscard]] std::vector<std::string> debugLines() const;

    struct Benchmark {
        bool running = false;
        bool done = false;
        double seconds = 0.0;
        double elapsed = 0.0;
        std::vector<float> cpu;  // ms per frame
        std::vector<float> gpu;
        std::vector<float> frame;  // wall-clock ms between frames
        std::size_t startRss = 0;
        std::size_t peakRss = 0;
        std::size_t endRss = 0;
        std::string finalStats;
        std::string workerStats;  // where the worker threads spent their time (terrain, decoration, light, mesh)
    };

    ScreenServices& services_;
    const ResourceManager& resources_;
    Window& window_;
    LevelInfo info_;
    std::shared_ptr<const BlockRegistry> registry_;
    std::shared_ptr<const BlockSupport> support_;  // what plants and double blocks need to stay (null: the game files are missing)
    double playerAgeTicks_ = 0.0;                    // game ticks since the world opened (the arms of the player in the inventory sway with it)
    BlockModels models_;
    ItemIcons itemIcons_;
    HandRenderer hand_;
    Particles particles_{models_};  // block bits and campfire smoke (render/particles.hpp)
    std::shared_ptr<WorldPipeline> pipeline_;  // the game's features and structures on overworld_ (null: the old decoration)
    // A Superflat world: its layers, and its one biome everywhere (the registry is null in any other world, or when the biomes cannot be read).
    struct FlatWorld {
        FlatSettings settings;
        std::shared_ptr<const worldgen::BiomeRegistry> registry;
        worldgen::BiomeId biome = 0;
        std::shared_ptr<const BiomeGrid> grid;
    };
    [[nodiscard]] static FlatWorld makeFlatWorld(const ResourceManager& resources, const LevelInfo& info);
    FlatWorld flatWorld_;
    std::shared_ptr<const worldgen::OverworldGenerator> overworld_;  // the game-exact terrain (null: Superflat or the simple fallback)
    WorldRenderer renderer_;
    Player player_;

    Inventory inventory_;
    AttributeBonuses equipment_;
    std::unique_ptr<InventoryMenu> inventoryMenu_;
    SelectedItemHighlight highlight_;
    Vitals vitals_;
    std::shared_ptr<WorldEdits> edits_ = std::make_shared<WorldEdits>();
    std::filesystem::path savePath_;
    bool savingEnabled_ = true;
    [[nodiscard]] static double saveEvery();  // ticks
    double lastSaveTicks_ = 0.0;
    double saveNoteUntil_ = 0.0;  // the note about a save, on the HUD's clock; -1: one has just begun
    void drawCornerFigure(GuiGraphics& g);
    void measureNearest(const Camera& cam);
    double nearestAt_ = 0.0;     // (seconds) when that was done last
    double figureUntil_ = 0.0;  // (nowMillis) the figure in the corner is there until then
#ifdef __3DS__
    PriorityPool saver_{1};  // (its own from the start: with no thread to be had the save stopped the game for seconds)
#endif
    std::future<bool> savingAside_;  // (it uses nothing of this session)
    std::mt19937 rng_{static_cast<std::mt19937::result_type>(randomSeed())};
    struct TakenItem {
        ItemEntity item;
        int age = 0;
    };
    std::vector<TakenItem> takenItems_;  // just picked up: drawn flying to the player for three ticks (ItemPickupParticle)
    ItemEntities itemEntities_;
    std::vector<ItemEntity> markers_;  // (Marker: data packs' own; their ids from kMarkerIds on)
    static constexpr int kMarkerIds = 1 << 29;
    int nextMarker_ = kMarkerIds;
    void placeKept(ItemEntity e) {  // a kept item or marker, back in the world
        if (!e.marker) return itemEntities_.add(std::move(e));
        if (e.id < kMarkerIds) e.id = nextMarker_;
        nextMarker_ = std::max(nextMarker_, e.id + 1);
        markers_.push_back(std::move(e));
    }
    ExperienceOrbs orbs_;
    int takeXpDelay_ = 0;
    bool bonusChestPending_ = false;
    std::shared_ptr<LootInbox> lootInbox_ = std::make_shared<LootInbox>();
    std::vector<std::pair<worldgen::ChunkExtras::Loot, int>> pendingLoot_;  // waiting for their chunk (and how many ticks they have waited)  // Player.takeXpDelay: ticks until the next orb may be taken
    // The game's three, then the data packs' (worldDimensions: a number keeps meaning the same one). Sized once, as the world opens.
    std::vector<DimensionState> dims_ = std::vector<DimensionState>(3);
    std::vector<std::string> dimensionIds_ = {"minecraft:overworld", "minecraft:the_nether", "minecraft:the_end"};
    void setUpDimensions();
    [[nodiscard]] const DimensionRules& rules() const { return dims_[static_cast<std::size_t>(dimension_)].rules; }
    [[nodiscard]] int dimensionIndex(std::string_view name) const;  // -1: the world has none of that name ("minecraft:" may be left off)
    [[nodiscard]] const std::string& dimensionId(int dimension) const { return dimensionIds_[static_cast<std::size_t>(std::clamp(dimension, 0, static_cast<int>(dimensionIds_.size()) - 1))]; }
    [[nodiscard]] bool preparePackDimension(int dimension);
    void readDimension(int dimension);
    int dimension_ = 0;
    Arrival arrival_;
    Trip trip_;
    int portalTicks_ = 0;
    float portalOverlay_ = 0.0f, portalOverlayO_ = 0.0f;
    static constexpr int kPortalWait = 10;  // Player.getDimensionChangingDelay
    int portalWait_ = 0;  // Entity.portalCooldown: ticks out of a portal before one works again
    struct PortalFrom {   // the portal the player went in by, where in it, and how fast
        int axis = 0;
        PortalShapes::Place place;
        std::array<double, 3> speed{};
    } portalFrom_;
    bool portalEdit_ = false;    // the portal code is changing blocks itself (their changes are not looked at again)
    bool dragonDead_ = false;
    bool dragonStarted_ = false;
    bool exitFrameChecked_ = false;  // (the exit portal's frame was looked for, and made if missing, this session)
    int exitPortalY_ = 0;             // the y of the exit portal's frame ring, for the dragon's landing bend (0: not found yet)
    int dragonGatewaysUsed_ = 0;      // the fight's gateways placed: each death took the next spot of the seed's shuffled ring (endGatewayRingPos)
    std::array<int, 3> pendingGatewayPos_{};  // a gateway to make once its chunks are in (a death's, or one broken and due again)
    struct DragonRespawn {
        DragonRespawnClock clock;
        std::array<int, 4> crystals{};  // the ones on the exit portal
        std::optional<std::array<double, 3>> beam;
    };
    std::optional<DragonRespawn> dragonRespawn_;  // ponytail: not saved; back in the End the four crystals start it over
    unsigned pendingSpikes_ = 0;                  // pillars to build again (a bit each), once their chunks are in (saved)
    bool pendingGateway_ = false;
    struct GatewayTrip {  // the player waits over `exit` until its chunks are in
        std::array<int, 3> from{}, exit{};
        bool known = false, pending = false;
    } gatewayTrip_;
    struct IslandSearch {  // where a new gateway leads, looked for on a worker
        GatewayTrip trip;
        std::atomic<bool> done{false};
    };
    std::shared_ptr<IslandSearch> islandSearch_;
    void searchForIsland();
    void startGatewayTrip(GatewayTrip trip);
    struct GatewayBeam {  // TheEndGatewayRenderer's beam: 200 ticks for a new gateway, 40 for one just used
        std::array<int, 3> pos{};
        long long start = 0;
        bool spawning = false;
    };
    std::vector<GatewayBeam> gatewayBeams_;
    std::vector<Particles::PortalBlock> endPortals_;  // the ones near the player, for their moving stars
    std::chrono::steady_clock::time_point endPortalsAt_{};
    void findEndPortals();
    int gatewayCooldown_ = 0;  // ticks until an end_gateway may take the player again
    // The exits an end_gateway leads to: worldgen's saved ones (end_gateway_return's, back to the End's spawn) come with the chunk's
    // extras on a worker thread; a dragon's gateway's searched-out one is found here. The game keeps both in the block entity.
    struct GatewayExitData {
        std::array<int, 3> exit{};
        bool exact = false;
        bool made = false;  // (found or made in play: kept in the save, as worldgen's come again with their chunks)
    };
    struct GatewayExits {
        std::mutex mutex;
        std::map<std::array<int, 3>, GatewayExitData> byPos;
    };
    std::shared_ptr<GatewayExits> gatewayExits_ = std::make_shared<GatewayExits>();
    std::unique_ptr<Mobs> mobSim_;  // the mobs that live in this world (singleplayer)
    int shieldTicks_ = -1;          // ticks the shield has been held up (-1: not); blocking from 5 (BlocksAttacks.block_delay_seconds 0.25)
    bool shieldOffhand_ = false;    // the shield held up is the off hand's
    int pearlCooldown_ = 0;
    int windCooldown_ = 0;  // a wind charge's use_cooldown: 10 ticks
    int hornCooldown_ = 0;  // (a goat horn: 140 ticks after it is played)
    int shieldCooldown_ = 0;  // a shield an axe disabled: ticks until it can be raised again (5 s)
    // BlocksAttacks: a shield up for 5 ticks takes a hit from (fromX, fromZ) in front of the player (wear, sound); true if it did.
    bool shieldBlocks(double fromX, double fromZ, float amount);         // ticks before another ender pearl can be thrown (EnderpearlItem: 20)
    Item attackItem_ = Item::Air;   // the item the attack strength was last counted for
    int sinceAttack_ = 100;         // ticks since the player last swung at a mob (the attack cooldown)
    StepClock stepClock_;
    bool wasInWater_ = false;
    int invulnerableTime_ = 0;   // ticks left of the protection after a hit (20 at a hit, only a stronger hit counts above 10)
    double scrollAccumulator_ = 0.0;  // ScrollWheelHandler: the wheel turned so far, in whole notches
    bool attackRawO_ = false, useRawO_ = false, attackLatched_ = false, useLatched_ = false;  // "Attack/Destroy" and "Use Item" as toggles
    float fovModifier_ = 1.0f, fovModifierO_ = 1.0f;  // Camera.fovModifier: the field of view widens when sprinting or flying, eased every tick
    int hurtTime_ = 0;           // ticks of the camera's tilt after a hit
    float lastHurt_ = 0.0f;      // the damage of the last hit
    float hurtDirection_ = 0.0f; // which way the view tilts, degrees (0 or 180)
    int airSupply_ = 300;      // LivingEntity.getAirSupply: 15 seconds of breath (the bubbles above the food bar), refilled four times as fast as it runs out
    int regenTimer_ = 0;       // FoodData.tickTimer: the slow and the fast healing and the starving count in it
    float exhaustion_ = 0.0f;  // FoodData.exhaustionLevel: at more than 4 the saturation (then the food) goes down by one
    bool dead_ = false;
    bool deathRequested_ = false;
    bool creditsRequested_ = false;
    bool seenCredits_ = false;  // (saved: they play once a world, ServerPlayer.seenCredits)
    // The hearts blink after a hit (Hud.extractPlayerHealth's own bookkeeping).
    long long healthBlinkTime_ = 0;
    int lastHealthShown_ = 20;
    int displayHealth_ = 20;
    double lastHealthMillis_ = 0.0;
    // F5 and the body seen from outside.
    int perspective_ = 0;
    std::unique_ptr<PlayerBodyRenderer> body_;
    std::map<int, std::unique_ptr<Texture2D>> frameIcons_;  // the pictures of what is in item frames, by item
    std::map<int, Item> thrownItems_;  // the entity types that are drawn as an item (an ender pearl, a snowball ...), by their number in the server's registry
    std::unique_ptr<MobRenderer> mobs_;  // the mobs of a server (and, with FALCON_TEST_MOBS, a row of them for a look)
    float walkPosition_ = 0.0f, walkSpeed_ = 0.0f, walkSpeedOld_ = 0.0f;  // WalkAnimationState
    // ElytraAnimationState: where the wings of the player's own elytra are held (X, Y, Z angles) and where they were a tick ago.
    float elytraX_ = 0.2617994f, elytraY_ = 0.0f, elytraZ_ = -0.2617994f, elytraXO_ = 0.2617994f, elytraYO_ = 0.0f, elytraZO_ = -0.2617994f;
    void wearTestItem();                       // FALCON_TEST_WEAR=item: puts it on once the world is ready (a test aid, for looking at armor and elytra)
    // ---- eating and drinking (game_session_use.cpp): LivingEntity.startUsingItem / updatingUsingItem / completeUsingItem and Consumable ----
    bool usingItem_ = false;
    bool usingSpyglass_ = false;
    float lastAspect_ = 16.0f / 9.0f;  // the window's width over its height, as of the last frame drawn (the zoom's cone is as wide as the view)
    [[nodiscard]] bool usingSpyglass() const { return usingSpyglass_; }
    void startUsingSpyglass();
    void stopUsingSpyglass();
    int useTicksLeft_ = 0;       // ticks of the use that are left
    int useDuration_ = 0;        // the whole use
    int usedSlot_ = -1;          // the hotbar slot of the item that is used (Inventory::kOffhand: the off hand's)
    bool offhandPass_ = false;   // the right click is being tried with the off hand (Minecraft.startUseItem: main hand, then off hand)
    std::int64_t stickUsedAt_ = 0;  // (when a carrot on a stick was last counted as used)
    int useActs_ = 0;            // counts swings and uses: the main hand's go did something if it moved
    bool useHeld_ = false;       // the use key is down (set every frame)
    [[nodiscard]] bool canConsume(const ItemStack& stack) const;  // Consumable.canConsume: food only when hungry (or always eatable, or in creative); anything else always
    void startUsingItem();
    void stopUsingItem();
    void tickUsingItem();
    void completeUsingItem();
    void emitUseEffects(const ItemType& type);                    // Consumable.emitParticlesAndSounds: the sound of a bite or a sip
    CloakState cloak_;                          // where the cape of the player's own body hangs from (ClientAvatarState)
    std::string localCapeHash_;                 // the cape of the signed-in account, once its picture has come
    std::unique_ptr<net::SkinFetcher> headSkins_;  // the skins of player heads standing in a server's world (made for the first one)
    void wantHeadSkins();  // those of every head of this dimension (it was just read)
    void wantHeadSkin(BlockStorage& head);         // finds the skin its profile names; pumpHeadSkins shows it once it is here
    void pumpHeadSkins();
    std::vector<std::pair<std::string, std::string>> headsToName_;  // heads of stacks whose account's skin is being looked up: the components, and whose
    // What is worn on a head and is no helmet (a skull, a pumpkin, a banner): CustomHeadLayer.
    void drawWornHead(const ItemStack& worn, const BodyHands& body, int sky, int block, const Matrix4f* viewProj = nullptr);
    [[nodiscard]] BodyPose selfPose();
    void wearOwnSkin(BodyPose& pose);  // the skin this player is seen in: the body, the screens' figure and the hand all take it from here
    void drawSelfItems(const Matrix4f& viewProj, const BodyHands& hands, int sky, int block);
    // Models drawn in a screen: `scale` GUI units a block, the point (0, 0, 0) `down` blocks under the middle of the box, turned by `turn`.
    void drawInScreen(GuiGraphics& g, int x0, int y0, int x1, int y1, float scale, float down, const Matrix4f& turn,
                      const std::function<void(const Matrix4f& viewProj, const std::array<double, 3>& cam)>& draw);
    std::unique_ptr<Texture2D> testCape_;       // FALCON_TEST_CAPE=<png>: a cape for every body that has none (a test aid)
    [[nodiscard]] const Texture2D* capeFor(const std::string& hash);  // the picture of a cape (by its hash) or the test cape; null for none
    void tickGlide();                          // what the glide of the player asks of the game (wear on the elytra, a crash, a server told)
    [[nodiscard]] bool gliderUsable();   // elytra are worn and can take one more point of wear (LivingEntity.canGlideUsing)
    float swimAmount_ = 0.0f, swimAmountOld_ = 0.0f;                        // Player.swimAmount: how far into the swimming pose (0 to 1)
    float bodyYaw_ = 0.0f, bodyYawOld_ = 0.0f;
    double hudTickAccumulator_ = 0.0;
    int framebufferWidth_ = 0, framebufferHeight_ = 0;
    // The right-hand side of the debug screen: the graphics lines never change (read once), the memory of the PC is read once a second.
    std::vector<std::string> gpuLines_;
    SystemMemory systemMemory_;
    double systemMemoryAge_ = 1.0e9;
    bool advancedTooltips_ = false;
    bool showHitboxes_ = false;      // F3 + B
    bool showChunkBorders_ = false;  // F3 + G
    int droppedCount_ = 0;
    std::optional<BlockHit> target_;
    void refreshHints();  // the console look's row of hints: worked out again every other tick
    std::string hints_;
    long long hintsTick_ = -1;
    HintState hintState_;  // (its names are the registries', which live as long as the world)
    ControlScheme hintScheme_{};
    decltype(ControlSettings::buttons) hintButtons_{};
    bool ready_ = false;
    bool opening_ = true;            // the world is being opened (not a portal or a respawn): prepare() had the first part of the bar
    float progress_ = 0.0f;          // 0..1: the chunks around the spawn and the player's section
    float smoothedProgress_ = 0.0f;  // what the bar shows: eases towards progress_ like the game's (0.2 of the gap per tick)
    double loadElapsed_ = 0.0;       // seconds spent on the loading screen
    double minLoadSeconds_ = 0.0;    // test hook: hold the loading screen at least this long
    bool showDebug_ = false;
    bool debugHeld_ = false;            // F3 is down
    bool debugCombo_ = false;           // a chord (F3 + something) was used while it was down: letting go must not toggle the screen
    bool switcherRequested_ = false;
    int previousGameType_ = -1;
    bool hudHidden_ = false;
    ChatComponent chat_;
    SubtitleOverlay subtitles_;  // the closed captions (options.showSubtitles)
    const Font* chatFont_ = nullptr;  // grabbed from the HUD's graphics, so a message can be wrapped when sent
    bool sneakLatched_ = false;   // "toggle" mode for Sneak and Sprint
    bool sprintLatched_ = false;
    double tickAccumulator_ = 0.0;  // seconds not yet turned into game ticks
    FluidSimulator lavaFluids_{FluidKind::Lava};  // the lava that flows (slower, and not as far, as water)
    std::vector<std::array<int, 3>> fluidTouched_;  // the cells the two simulators changed this tick, for what water and lava do to each other
    FluidSimulator fluids_;         // the water that flows: wakes when a block next to it changes, runs once a game tick
    int waterVisionTicks_ = 0;      // ticks the eyes have been under water (0..600): the underwater fog clears as it grows
    WaterFogTable waterFogs_;       // each biome's water fog colour and reach
    double partialTick_ = 0.0;      // how far the frame is into the next tick (0..1), for the interpolated camera
    std::array<double, 3> spawn_{};
    // The spawn still being looked for (a new session's: on a worker, while the loading screen draws); placeAtSpawn() takes it once found.
    std::future<TerrainGenerator::Spawn> spawnSearch_;
    bool spawnKept_ = false;  // (falcon_spawn.txt has it)
    bool playerPlaced_ = false;  // (the save or a teleport put the player somewhere: the spawn found later does not move them)
    void placeAtSpawn();
    // The world spawn as the game hands it out: spawn_, or the border's centre column when spawn_ lies outside the border.
    [[nodiscard]] std::array<double, 3> worldSpawn() const;
    double breakCooldown_ = 0.0;
    // Digging in survival (the game's MultiPlayerGameMode): the block being dug, how much of it is gone, the game ticks spent on it, the pause after one broke.
    std::optional<std::array<int, 3>> digPos_;
    int digFace_ = 0;  // the face of the block that is being dug (the server wants it)
    float digProgress_ = 0.0f;
    int digTicks_ = 0;
    int digDelay_ = 0;
    bool digHeld_ = false;  // the attack button was down last frame
    bool attackStale_ = false, useStale_ = false;  // its button has not been let go of since a menu was open
    Item digItem_ = Item::Air;
    double digClock_ = 0.0;
    std::shared_ptr<const BlockBehaviours> behaviours_;  // which blocks fall, burn or explode (null: the game files are missing)
    std::unique_ptr<BlockPhysics> physics_;              // falling blocks, fire, TNT
    std::unique_ptr<Redstone> redstone_;                 // power, dust, repeaters, lamps, doors ...
    struct LandedBlock {
        std::array<int, 3> pos;
        std::uint32_t asked;  // the mesh that has it (WorldRenderer::meshAsked)
        long long until;
        std::optional<Block> as;  // what is drawn, when it isn't the block there (a server's transient block)
    };
    std::vector<LandedBlock> landedBlocks_;
    std::shared_ptr<const CommandTree> commands_;
    mutable std::map<std::string, std::vector<std::string>> registryNames_;  // the ids of a registry, for the argument checks and the suggestions
    std::map<std::string, std::string> gameRules_;                           // game rules set by /gamerule (the others have their defaults)
    std::map<std::string, std::int64_t> stats_;                              // the statistics (see addStat), saved with the world
    std::set<std::string> advancements_;                                     // the advancements that are done ("story/mine_stone") and the criteria that are met ("story/mine_stone#cobblestone"), saved
    std::set<std::string> newRecipes_;  // of those, the ones the book has not shown yet (they bounce; ponytail: not saved)
    std::set<std::string> recipes_;  // the recipes unlocked (their ids: "oak_planks"), saved with the player
    RecipeToast advancementToast_;   // "Advancement Made!": one after the other
    std::vector<AdvancementDef> toastQueue_;
    AdvancementDef toastShown_;
    std::optional<std::string> advancementTab_;
    std::vector<AdvancementDef> serverAdvancements_;  // what advancementTree_ is made of on a server
    RecipeToast recipeToast_;        // the toast for the recipes unlocked just now (not saved)
    int recipeBook_ = 0;  // the books open and filtering (saved; see recipeBookOpen)
    std::shared_ptr<const AdvancementTree> advancementTree_;                 // what the game's advancements are (read once)
    std::array<double, 3> statPosition_{0.0, 0.0, 0.0};                      // where the player was a tick ago: the distances are the steps from it
    bool statPositionKnown_ = false;
    int difficulty_ = 2;
    long long dayTime_ = 0;   // a new world starts at sunrise, as the game's do
    long long gameTime_ = 0;
    std::int32_t enchantmentSeed_ = 0;
    bool placeCushion(const BlockHit& hit, double hitY);
    bool placeArmorStand(const BlockHit& hit);
    bool placeBoat(const std::array<double, 3>& eye, const std::array<double, 3>& look);  // Player.enchantmentSeed: the enchanting table's offers (a new one after each enchanting); set at start
    bool timeFrozen_ = false;  // --time
    bool timePaused_ = false;  // /time pause
    double timeRate_ = 1.0;    // /time rate: how fast the day goes (1: normal)
    double timeFraction_ = 0.0;  // the part of a tick a rate other than 1 has gathered
    std::shared_ptr<const daycycle::Timeline> timeline_;  // the game's own day (null: the closed-form approximation)
    int burnTicks_ = 0;  // how long the player is still on fire
    std::unique_ptr<BlockTags> blockTags_;
    std::filesystem::path dataRoot_;
    std::unique_ptr<net::MultiplayerClient> remote_;  // the server this session plays on (null: a world of this computer)
    net::RemoteHandler remoteHandler_;
    std::string remoteLost_, transferTo_;
    int lastInputFlags_ = 0;
    std::unique_ptr<net::SkinFetcher> localSkins_;                                   // the signed-in account's own skin, looked up at the platform vendor
    std::map<std::string, std::unique_ptr<Texture2D>> skinTextures_;                  // downloaded skins by their hash
    std::map<std::string, bool> skinSlim_;
    std::string localSkinHash_;                                                        // the skin of this player (empty: not here yet)
    std::unique_ptr<RemoteMenu> remoteMenu_;  // the container a server opened (kept after it is closed, so that nothing points at a menu that is gone)
    std::string remoteMenuTitle_;
    BlockStorages storages_;                                // what the chests, furnaces ... of this world hold
    SimpleContainer enderChest_{27};                        // the player's own ender chest (the same behind every ender chest block)
    std::unique_ptr<CompoundContainer> openCompound_;       // the two halves of the double chest that is open
    std::optional<std::array<int, 3>> openStoragePos_;      // the block whose window is open (a furnace's numbers follow it)
    bool unsupportedHint_ = false;                          // "cannot show this window yet" was said for this click
    std::vector<std::string> menuTypeNames_;  // the names of the menu types by their number in the server's registry
    bool remoteMenuOpen_ = false, containerOpenRequested_ = false, containerCloseRequested_ = false;
    bool selfOnFire_ = false;                  // the server says the player burns
    int lastHeldSent_ = -1;                    // the hotbar slot the server knows is in the hand
    bool usingRemote_ = false;                 // an item is being used (eaten, drawn) on a server: the release must be told
    std::array<ItemStack, 41> remoteSlots_{};  // what the server thinks the inventory holds (to tell it only what differs)
    bool lastSprintSent_ = false;
    bool lastFlyingSent_ = false;
    bool loadedSent_ = false;
    bool remoteTeleported_ = false;  // the server has put the player somewhere
    std::optional<BoatBody> boat_;   // the boat the player steers, worked out here
    int boatEntity_ = -1;            // its entity number
    int ridingEntity_ = -1;          // what the player sat in last tick (to see the moment of boarding)
    std::unique_ptr<MiningRules> mining_;
    std::unique_ptr<BlockLoot> loot_;
    double placeCooldown_ = 0.0;
    double fps_ = 0.0;
    double missingTold_ = 0.0;  // (RenderStats::missingChunks and missingLooks at the last of those logs)
    long missingLooksTold_ = 0;
    double renderLogAge_ = 0.0;  // seconds since the log last said how the world draws (every ten while a world is open)
    int loggedTicks_ = 0;           // the game ticks run since then, and how long they took (the render log says)
    double loggedTickMillis_ = 0.0;
    double frameMillis_ = 0.0;
    double cpuMillis_ = 0.0;
    double fpsAccumulated_ = 0.0;
    int fpsFrames_ = 0;
    bool pinnedPose_ = false;  // teleported: the camera stays where it was put
    bool trimPending_ = false;  // a burst of loading happened: give the memory it used back once things are quiet
    double quietSeconds_ = 0.0;
    Benchmark benchmark_;
};

}  // namespace falcon
