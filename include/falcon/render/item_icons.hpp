#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/world/item_registry.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/util/console.hpp"

#include <nlohmann/json_fwd.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace falcon {

// One drawable part of an item's picture: a model file and the colours of its tint indices.
struct IconPart {
    std::string model;                 // "item/diamond_pickaxe", "block/stone"
    std::vector<std::uint32_t> tints;  // tint index -> 0xRRGGBB (an index past the end is not tinted)
    std::vector<std::uint8_t> fromStack;  // per tint index: 1 when that tint takes the colour of the stack itself (dye, potion) if the stack has one; `tints` then holds the item's own
    // The tints with the colour of the stack (its dyed_color, or the colour of its potion) where a tint takes it.
    [[nodiscard]] std::vector<std::uint32_t> tintsFor(int stackColor) const {
        std::vector<std::uint32_t> out = tints;
        if (stackColor >= 0) {
            for (std::size_t i = 0; i < out.size() && i < fromStack.size(); ++i) {
                if (fromStack[i] != 0) out[i] = static_cast<std::uint32_t>(stackColor) & 0xFFFFFFu;
            }
        }
        return out;
    }
    // A model the game draws with code instead of geometry ("banner", "chest", "shield", "head", ...): `model` is then its
    // base model, and the picture is a stand-in.
    std::string special;
    std::string specialDetail;         // the banner's colour, the head's kind
    std::string specialTexture;        // a chest's texture ("normal", "ender" ...)
    std::string specialPose;           // a copper golem statue's ("standing", "sitting" ...)
    // The definition's transformations down to this part (3 x 4, row major): where its model stands in the item's cube, before the display transform.
    std::array<double, 12> at{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    // Its geometry with `at` in it: the model's own, or what the game's code draws (BlockModels::specialItemQuads). Empty for a flat model and for a
    // special type that is not known.
    [[nodiscard]] std::vector<ExtraQuad> geometry(const BlockModels& models, const ItemModelInfo& info, const std::vector<std::uint32_t>& tints, const ItemStack* stack) const;
};

struct ResolvedItemModel {
    std::vector<IconPart> parts;  // drawn in order (a composite has several)
    bool empty = false;           // the "empty" model, or one that shows nothing
    bool missing = false;         // there is no definition for the item at all
};

// What an items/<name>.json definition shows in a menu: the "model" itself; for a condition its off branch, for a select on the
// display context its "gui" case, for any other select or range_dispatch its fallback (else the first case); a composite is all
// its models. `colors` (may be null) gives the grass colour of "grass" tints.
// `context` is the display context being rendered for: "gui" for the menu/hotbar icon, "firstperson_righthand" /
// "firstperson_lefthand" for the held item (a spear, for instance, has a flat icon but a 3D in-hand model).
[[nodiscard]] ResolvedItemModel resolveItemModel(const nlohmann::json& definition, const BlockModels* colors, const std::string& context = "gui");

// The compass and clock in the hand: items/compass.json and clock.json pick their picture by a range_dispatch, which the held item
// does not run (it takes the first). These give the picture the game would pick, as an item/ model name for the hand's variant.
[[nodiscard]] const char* dimensionId(int dimension);  // "minecraft:the_nether" and so on, as the components write them
// Where the compass needle points, as a fraction of a turn clockwise from the way the player faces (0: straight ahead, 0.25: on the
// player's right). yawDegrees is the player's yaw (0 south, 90 west, as the game counts it).
[[nodiscard]] double compassTurn(double x, double z, double yawDegrees, double targetX, double targetZ);
[[nodiscard]] std::string compassModel(double turn, const char* item = "compass");  // item/<item>_NN for that turn (recovery_compass too)
[[nodiscard]] std::string clockModel(double dayFraction);  // item/clock_NN for daycycle::timeOfDay (0 at noon, 0.5 at midnight)
// The block a compass tracks (its lodestone_tracker component, written by useToolOnBlock), if it is in this dimension.
[[nodiscard]] std::optional<std::array<int, 3>> trackedLodestone(const std::string& components, int dimension);

// The picture a compass, recovery compass or clock shows now, wherever it is drawn (hotbar, inventory, hand, dropped, framed). As the
// game's CompassAngleState and Time properties: one needle per kind, moved at most once a game tick when it is asked for, easing toward
// its target with a damped wobble (NeedleDirectionHelper.Wobbler); with nothing to point at (the Nether, the End, a lodestone elsewhere)
// the compass spins at random, and outside the Overworld so does the clock. Main thread only.
class ItemDials {
public:
    struct World {
        long long gameTime = 0;
        int dimension = 0;
        double x = 0.0, z = 0.0;  // the player
        float yaw = 0.0f;
        double spawnX = 0.0, spawnZ = 0.0;  // the world spawn (in the Overworld)
        long long dayTime = 0;
        std::optional<std::array<int, 3>> lastDeath;  // where the player last died, for the recovery compass
        int lastDeathDimension = 0;
    };
    World world;  // set once a frame by the session

    // The model of a dial stack ("item/compass_07"), or "" for any other item. The player's own (the hotbar, the inventory, the hand) wobble;
    // one in a frame or on the ground (`at` set: where it is and the way it faces) points straight, as the game draws an item its owner is not the player.
    struct At {
        double x, z;
        float yaw;
    };
    // `seed` is the game's per-slot seed (an entity's id, the slot's place): a compass out of the Overworld spins from it, so copies differ.
    [[nodiscard]] std::string model(const ItemStack& stack, const At* at = nullptr, int seed = 0) { return stack.isEmpty() ? std::string() : model(stack.type().name, stack.components, at, seed); }
    [[nodiscard]] std::string model(const std::string& item, const std::string& components, const At* at = nullptr, int seed = 0);  // (by the item's name)

    struct Needle {  // NeedleDirectionHelper.Wobbler
        float rotation = 0.0f, delta = 0.0f;
        long long tick = -1;
        float at(long long gameTime, float target, float factor);
    };

private:
    Needle clock_[2];  // the Overworld's time, the random one elsewhere (items/clock.json has one of each)
    Needle aim_[2];    // the compass and the recovery compass turned with the player
    Needle spin_[2];   // and spinning with nothing to point at
    unsigned seed_ = 12345u;  // ponytail: the game offsets each slot's spin by its seed; here every copy spins alike
    float random();
};

// The pictures of items that menus and the hotbar show. Flat items (the "generated" models) are their layer textures put on top
// of each other and tinted; block models are rasterised like the game's "gui" display transform says (30 degrees tilt, 225 turn,
// 0.625 scale for a block), on the CPU, from the same baked models the world uses; models the game draws with code (banners,
// chests, beds, skulls, shields...) get a stand-in picture. A model that cannot be found shows the missing texture.
// Pictures are made the first time they are asked for and kept in one texture atlas.
class ItemIcons {
public:
#ifdef FALCON_CONSOLE  // (640 x 480: the GUI scale is 2 at most, so 32-pixel icons; 1 MB instead of 8, which the Wii did not have)
    static constexpr int kMaxSize = 32;
    static constexpr int kColumns = 32;
    static constexpr int kRows = 8;  // room for 256 icons
#else
    static constexpr int kMaxSize = 64;  // the atlas cell stride; an icon renders at 16 * guiScale pixels, up to this
    static constexpr int kColumns = 32;
    static constexpr int kRows = 16;  // room for 512 icons; the oldest are reused after that
#endif

    explicit ItemIcons(BlockModels& models);
    ~ItemIcons();
    ItemIcons(const ItemIcons&) = delete;
    ItemIcons& operator=(const ItemIcons&) = delete;

    struct Slot {
        float u = 0.0f;  // top-left of the icon in the atlas texture, in pixels
        float v = 0.0f;
    };
    // Pictures are read and made on the background thread only, and slot() has none until then: a menu that opens shows its items a few at a time
    // instead of stopping the game until all are there (the Wii: ~60 pictures, each a read of the card and a change of the atlas, in one frame).
    bool inBackground = false;
    // Where the picture of an item is (made now if it is new, but see inBackground: none until it is there, so ask again next frame). Needs a GL
    // context (the atlas is made with the first picture).
    [[nodiscard]] std::optional<Slot> slot(const ItemStack& stack, int seed = 0);
    // A menu picture that is no item (LCE's "lce:icon_food" and so on), which the launcher put among the baked icons from the player's own
    // Xbox 360 copy. hasPicture: whether that file has it, baked for the GUI scale in use; pictureSlot: as slot().
    [[nodiscard]] bool hasPicture(const std::string& key) { return baked(key, nullptr); }
    [[nodiscard]] std::optional<Slot> pictureSlot(const std::string& key);
    [[nodiscard]] const Texture2D& texture() const { return atlas_; }
    // Makes the pictures' texture now (it needs a GL context), not at the first picture: on the Wii half a megabyte in one piece is there when a
    // world opens and may not be when the inventory does.
    void makeAtlas();
    void reload();  // other resource packs are on: every picture is made anew
    // The GUI scale in use: icons are rendered at 16 * guiScale pixels so they draw at 1:1 (crisp, not resampled). When the
    // scale changes the icons are re-made at the new size. Call once a frame before drawing items.
    void setScale(int guiScale);
    // How many pixels of the atlas one icon fills now (the source size to blit from: see drawItem).
    [[nodiscard]] int iconPixels() const { return iconPixels_.load(std::memory_order_relaxed); }

    // Asks for the picture of an item to be made in the background, so that slot() finds it ready. Reading an item's files costs
    // some milliseconds, a whole creative tab some dozens of them, which would show as a hitch if it were all done in one frame.
    // Cheap to call every frame for items that are on screen or about to be.
    void prefetch(const ItemStack& stack);
    // For tests: waits until everything asked for with prefetch() is made, and how many pictures wait to be put in the atlas.
    void waitForPrefetch();
    // The picture made in the background for a key, taken away; none if it is not there (yet). With inBackground, asking is what gets it made: those
    // asked for here (what is on screen) come before those of prefetch(), and one not asked for again for a while is dropped unmade.
    [[nodiscard]] std::optional<Image> takeReady(const std::string& key);
    // False when there is no memory for the thread.
    bool ask(const std::string& key, const ItemStack& stack, const std::string& dial = {}, bool onScreen = true);
    [[nodiscard]] std::size_t readyCount();

    // The picture itself, `size` x `size`, transparent around the item (no GL needed).
    [[nodiscard]] Image render(const ItemStack& stack, int size);
    // The same for an item model by name (the items/<name>.json that an item's "item_model" component names): a name that has no
    // definition gives the missing texture on a cube, like the game.
    [[nodiscard]] Image renderModel(const std::string& itemModel, int size, int stackColor = -1);
    [[nodiscard]] static std::string iconKey(const ItemStack& stack);
    [[nodiscard]] std::string keyOf(const ItemStack& stack) const;  // iconKey, and a player head's own skin once it is there
    [[nodiscard]] std::string kindOfModel(const std::string& itemModel);
    // What an item's definition resolves to (cached); for tests and reports.
    // What an item's definition resolves to for a display context (default "gui"; held items pass a first-person context so a
    // spear uses its 3D in-hand model instead of its flat icon). Cached per (item, context).
    [[nodiscard]] const ResolvedItemModel& resolved(const std::string& itemModel, const std::string& context = "gui");
    // How a picture was made, for the report: "flat", "block", "stand-in", "missing", "empty".
    [[nodiscard]] std::string kindOf(const ItemStack& stack);
    [[nodiscard]] std::size_t cachedCount() const { return cell_.size(); }

    ItemDials dials;  // the compass and clock pictures: slot() and the hand renderer ask it (the session sets its world each frame)

private:
    struct Rendered;
    [[nodiscard]] Rendered renderPart(const IconPart& part, int size, int stackColor = -1);
    [[nodiscard]] Rendered renderParts(const std::vector<IconPart>& parts, std::size_t from, std::size_t& used, int size, int stackColor);

    struct Wanted {
        std::string key;
        ItemStack stack;   // (empty: a menu picture that is no item)
        std::string dial;  // the model of a compass or clock
    };
    struct Asked {
        std::chrono::steady_clock::time_point last;  // when it was last asked for
        bool onScreen = false;
    };
    void workerLoop();
    [[nodiscard]] Image make(const Wanted& wanted);
    [[nodiscard]] Image dialPicture(const std::string& model, int size);
    [[nodiscard]] const ResolvedItemModel& resolvedLocked(const std::string& itemModel, const std::string& context = "gui");
    int putInAtlas(const std::string& key, const Image& picture);  // the cell it went to (the one drawn longest ago is reused when all are taken)
    [[nodiscard]] std::optional<Slot> cell(const std::string& key);  // where a picture in the atlas is
    void putReadyInAtlas();
    [[nodiscard]] static Slot slotAt(int index);

    BlockModels& models_;
    Texture2D atlas_;
    std::unordered_map<std::string, int> cell_;  // main thread only
    int next_ = 0;
    std::array<unsigned, static_cast<std::size_t>(kColumns) * kRows> used_{};  // per cell, when it was last asked for (by uses_)
    unsigned uses_ = 0;
    std::chrono::steady_clock::time_point lastPut_{};
    std::unordered_map<std::string, std::string> lastDial_;  // the key a compass or clock was last shown under, by its item
    std::atomic<int> iconPixels_{48};  // read by the background worker too

    // Making a picture touches these: one picture at a time, from the main thread or the worker.
    std::mutex renderMutex_;
    std::unordered_map<std::string, ResolvedItemModel> resolved_;
    std::unordered_map<std::string, Image> textures_;  // item textures, first animation frame

    // The background work.
    std::mutex queueMutex_;
    std::condition_variable wake_;
    std::condition_variable idle_;
    std::deque<Wanted> onScreen_;  // first these
    std::deque<Wanted> queue_;
    std::unordered_map<std::string, Asked> queued_;  // asked for and not yet in ready_
    std::unordered_map<std::string, Image> ready_;
    bool busy_ = false;
    bool stopping_ = false;
    std::thread worker_;

    // Icons baked on the PC (ports/wii/tools/bake_icons.cpp), read from their file instead of made: FALCON_BAKED_ICONS names it (sd:/falcon/icons.bin
    // on the Wii). The index is read the first time an icon is wanted, or with the atlas, before any thread asks; the file is one reader's at a time.
    bool baked(const std::string& key, Image* out);  // (null out: only whether it is there at the icon size in use, which reads nothing)
    void readBakedIndex();
    std::mutex bakedMutex_;
    std::atomic<bool> bakedTried_{false};  // (the index is never changed after)
    bool usePackIcons_ = false;  // (a resource pack may have pictures of its own: the baked ones are the game's)
    std::FILE* bakedFile_ = nullptr;
    int bakedSize_ = 0;
    long bakedPixels_ = 0;  // where the pixels start in the file
    struct Baked {
        std::uint32_t offset = 0;
        std::uint16_t length = 0;  // (0: not packed, a file of before 0.2.2)
    };
    std::unordered_map<std::string, Baked> bakedIndex_;
    std::vector<unsigned char> bakedWindow_;  // the 32 KB of the file read last: ~40 pictures that lie side by side in the creative menu too
    long bakedWindowAt_ = 0;
};

}  // namespace falcon
