#pragma once

#include "falcon/assets/resource_manager.hpp"
#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/block_models.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/item_icons.hpp"
#include "falcon/util/first_use.hpp"
#include "falcon/world/block_physics.hpp"
#include "falcon/world/item_entity.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/mesher.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace falcon {

class WorldRenderer;

// The game's light map colour for a sky and a block light level (0..15) and the Brightness option: what the world's shader multiplies a surface by.
[[nodiscard]] std::array<float, 3> entityLightColor(int sky, int block, float gamma);
// What the sky does to the light of everything drawn apart from the world meshes (its factor and colour, the ambient light): set each frame from the day cycle.
void setEntitySkyLight(float factor, const std::array<float, 3>& color, const std::array<float, 3>& ambient);
// The darkness effect on that light (as WorldRenderer::setDarkness): `scale` off every level, `blend` off the Brightness option.
void setEntityDarkness(float scale, float blend);
void setEntityBossDarkness(float amount);  // (as WorldRenderer::setBossDarkness)
// The Glint Speed and Glint Strength options, for the enchantment glint on items and armour in the world: set each frame.
void setGlintOptions(float speed, float strength);

// What the hand needs to know about the frame.
struct HandFrame {
    int width = 854;
    int height = 480;
    double partialTick = 0.0;
    float yaw = 0.0f;    // the view, degrees
    float pitch = 0.0f;
    bool rightHanded = true;  // which side the main hand is on (the Main Hand option)
    bool sleeve = true;       // the sleeve layer of that arm is shown (Skin Customization)
    bool offSleeve = true;    // and of the other arm
    int sky = 15;             // light at the player's eyes, 0..15
    int block = 0;
    float brightness = 0.5f;  // the Brightness option
    Matrix4f bob = Matrix4f::identity();  // view bobbing (identity when off)
    // An item being eaten or drunk (ItemUseAnimation EAT / DRINK): the hand brings it to the mouth. useDuration is the whole use in ticks (0: not being used) and useRemaining
    // the ticks left, counted as the game does: ticks left - the part of this tick + 1.
    int useDuration = 0;
    float bowDrawn = -1.0f;  // ticks a bow has been drawn (with the part of the tick); below 0: not drawing
    int rodCast = 0;              // the fishing rod whose hook is out: 1 in the main hand, 2 in the off hand (its cast picture)
    float tridentDrawn = -1.0f;   // ticks a trident has been held back to throw; below 0: not
    bool tridentOffhand = false;
    float crossbowDrawn = -1.0f;  // ticks a crossbow has been charged (with the part of the tick); below 0: not charging
    int crossbowCharge = 25;      // ticks a full charge takes
    bool crossbowOffhand = false; // the charging crossbow is the off hand's
    bool bowOffhand = false;      // the bow being drawn is the off hand's
    float useRemaining = 0.0f;
    bool useOffhand = false;  // the eaten item is the off hand's
    int blocking = 0;         // a shield held up: 1 in the main hand, 2 in the off hand (its shield_blocking transform)
};

// The player's hand in first person: the bare arm (from the skin) or the held item at the bottom right (or left) of the
// screen, with the game's equip, swing and sway animations. The numbers are those of the game's ItemInHandRenderer: the
// arm and item are placed by a chain of translations and rotations that depends on the swing and equip progress.
// How one player's hands move (HandRenderer has the one it draws).
struct HandMotion {
    ItemStack shown_;                 // the stack being drawn (the old one until it has been lowered)
    float mainHandHeight_ = 0.0f, oMainHandHeight_ = 0.0f;
    ItemStack offShown_;              // the same for the off hand
    float offHandHeight_ = 0.0f, oOffHandHeight_ = 0.0f;
    bool swinging_ = false;
    bool swingOff_ = false;
    int swingTime_ = 0;
    float attackAnim_ = 0.0f, oAttackAnim_ = 0.0f;
    float xBob_ = 0.0f, yBob_ = 0.0f, xBobO_ = 0.0f, yBobO_ = 0.0f;
    int attackTicker_ = 100;
    bool started_ = false;
    ItemStack held_;
};

class HandRenderer : private HandMotion {
public:
    [[nodiscard]] HandMotion& motion() { return *this; }  // (splitscreen puts the other player's in its place)
    HandRenderer(const ResourceManager& resources, BlockModels& models, ItemIcons& icons);
    ~HandRenderer();
    HandRenderer(const HandRenderer&) = delete;
    HandRenderer& operator=(const HandRenderer&) = delete;

    // Once per game tick, with the stacks in the main hand and the off hand and the view angles.
    void tick(const ItemStack& held, const ItemStack& offhand, float yaw, float pitch);
    // An attack, a block broken or placed: starts the swing (a swing already past its middle restarts).
    void swing(bool offhand = false);  // (LivingEntity.swingingArm: which hand the one swing is drawn on)
    // Attacking the air starts the attack cooldown over (the hand dips a little while it recovers).
    void resetAttackStrength() { attackTicker_ = 0; }

    // Draws the hand over the world (clears the depth buffer first).
    void render(WorldRenderer& world, const HandFrame& frame);
    // A filled map's picture (128 x 128, null when it has none yet), for a map held in either hand (set by the session).
    std::function<const Texture2D*(const ItemStack&)> mapTexture;
    // Draws the items lying in the world (ItemEntityRenderer): each bobs and turns slowly, a bigger stack is drawn as a few copies. `viewProj` is the
    // frame's view and projection (the world is drawn relative to the camera, which is at `cam`).
    void renderGroundItems(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::vector<ItemEntity>& items, double partialTick,
                           double reach = 64.0);  // (`reach`: none is drawn farther off, in blocks)

    // Draws an item in the hand of a player seen from outside (ItemInHandLayer): `arm` is the arm's place in the camera-relative world (PlayerBodyRenderer's BodyHands); the item is
    // turned a quarter and a half over, moved to the palm and then placed as its own model says for the third-person view.
    void renderItemInHand(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& arm, bool left, int sky, int block,
                          const std::string& variant = {});  // variant: a model in place of the item's own ("item/fishing_rod_cast")
    // CustomHeadLayer: an item worn on a mob's head (`head` its head's place, BodyHands::head), with its HEAD display transform.
    void reload() {  // other resource packs are on
        heldModels_.clear(), dialModels_.clear(), building_.clear(), dialReads_.clear(), dialsRead_.clear();
        mapBackground_ = {}, mapBackgroundTried_ = false;
        loadSkin();
    }
    void renderOnHead(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& head, int sky, int block);
    // FoxHeldItemLayer: an item in a fox's mouth (its head's place from MobRenderer), as it lies on the ground.
    // PandaHoldsItemLayer: an item at (x, y, z) in a mob model's space (`place`), as it lies on the ground.
    void renderGroundAt(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& place, double x, double y, double z, int sky, int block);
    void renderInMouth(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 16>& head, bool sleeping, bool baby, int sky, int block);
    // Draws the item in an item frame (ItemFrameRenderer): `middle` is the frame entity's place relative to the camera, `out` the way it
    // faces, `yaw` / `pitch` its turn as the frame is drawn, `rotation` its eighths of a turn; the item's model at half size and its FIXED
    // transform, with its glint.
    void renderFramed(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 3>& middle, const std::array<double, 3>& out, float yaw, float pitch,
                      int rotation, int sky, int block, const std::string& variant = {});  // variant: a compass's picture as the frame turns it
    // ShelfRenderer: an item on a shelf, a quarter size with its ON_SHELF transform, centred on its own height. `middle` is the slot's place
    // relative to the camera, `yaw` the shelf's turn.
    // CampfireRenderer: an item lying on its back at `at`, turned by `yaw`.
    void renderLying(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 3>& at, float yaw, int sky, int block);
    void renderOnShelf(WorldRenderer& world, const Matrix4f& viewProj, const ItemStack& stack, const std::array<double, 3>& middle, float yaw, int sky, int block);

    // Draws the blocks that fall and the TNT that burns (FallingBlockRenderer, TntRenderer): a whole block, the TNT swelling and flashing white at the end.
    void renderBlockEntities(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<FallingBlock>& falling, const std::vector<PrimedTnt>& tnt, const std::array<double, 3>& cam,
                             double partialTick);
    // Draws the blocks a piston is moving (PistonHeadRenderer): each block state with its corner at a place in the world.
    // `quads` (one list per block) stand for the blocks' own icon quads when given (a chest's lid half open).
    void renderMovingBlocks(WorldRenderer& world, const Matrix4f& viewProj, const std::vector<std::pair<Block, std::array<double, 3>>>& blocks, const std::array<double, 3>& cam,
                            const std::vector<std::vector<ModelQuad>>* quads = nullptr, const std::vector<std::vector<std::uint32_t>>* colours = nullptr);  // colours: each quad's, in place of its tint

    // The block a minecart carries (AbstractMinecartRenderer.renderMinecartContents): in the cart's pose (its feet at `position`, `yaw`, the
    // slope's `pitch`), three quarters big, `offset` sixteenths up; a TNT cart's block swells and flashes white as its `fuse` (ticks, the
    // partial tick taken off; below 0: not lit) runs out. `sky` and `blockLight` are the light where the cart is.
    void renderCartBlock(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, Block block, const std::array<double, 3>& position, float yaw, float pitch,
                         int offset, double fuse, int sky, int blockLight);

    // The block inside a sulfur cube (SulfurCubeInnerLayer): whole, in the middle of it, `scale` times its size; `fuse` as above.
    void renderCubeBlock(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, Block block, const std::array<double, 3>& position, float yaw, double scale,
                         double fuse, int sky, int blockLight);

    // The block an enderman holds (CarriedBlockLayer): half big, in front of its chest, its feet at `position`.
    void renderCarriedBlock(WorldRenderer& world, const Matrix4f& viewProj, const std::array<double, 3>& cam, Block block, const std::array<double, 3>& position, float yaw, int sky, int blockLight);

    // For tests: the progress values the animation has now.
    [[nodiscard]] float swingProgress(double partialTick) const;
    [[nodiscard]] float equipProgress(double partialTick) const;

private:
    [[nodiscard]] std::vector<MeshVertex> looseBlock(Block block, bool white, int sky, int blockLight) const;
    struct HeldModel {
        std::vector<MeshVertex> vertices;  // in the model's own 0..1 space
        std::vector<MeshVertex> glint;     // the same surface for the enchantment glint: a flat item's faces cut to its opaque pixels
        DisplayTransform firstRight, firstLeft;
        DisplayTransform ground;      // lying in the world
        DisplayTransform fixed;       // in an item frame
        DisplayTransform onShelf;     // on a shelf
        float shelfMinY = 0.0f, shelfMaxY = 0.0f;  // the item's y-extent under onShelf, centred on its model (set once, in buildHeldModel)
        DisplayTransform thirdRight;  // in the right hand of the player seen from outside
        DisplayTransform thirdLeft;   // and in the left
        DisplayTransform head;        // worn on the head (a banner on a raid captain)
        bool empty = true;
        std::uint32_t id = 0;         // no two models built have the same (what the graphics card keeps goes by it)
        std::chrono::steady_clock::time_point used;  // last asked for
    };
    const HeldModel& modelFor(const ItemStack& stack, const std::string& variant = {});
    HeldModel buildHeldModel(const ItemStack& stack, const std::string& variant = {});  // variant: another item model in place of its own (a bow pulled back)
    // The bare arm (renderPlayerArm); `pre` (column-major) goes between the sway and the arm's own placement.
    void drawArm(const HandFrame& frame, float side, float swing, float equip, float swayX, float swayY, const std::array<double, 16>* pre = nullptr);
    void drawHand(const HandFrame& frame, bool right, const std::array<double, 16>& pose);  // PlayerRenderer.renderHand: the arm and its sleeve at `pose`
    void drawHeldItem(WorldRenderer& world, const HandFrame& frame, const ItemStack& stack, float side, float swing, float equip, float swayX, float swayY, bool mainHand);
    void drawMap(const HandFrame& frame, const ItemStack& stack, float side, bool twoHanded, float swing, float equip, float swayX, float swayY);
    // The enchantment glint over a held model just drawn with `mvp` (ItemRenderer's foil pass: enchanted_glint_item added over its own pixels).
    void drawGlint(const Matrix4f& mvp, const std::vector<MeshVertex>& vertices);
    Texture2D mapBackground_;
    bool mapBackgroundTried_ = false;
    Texture2D glint_;
    bool glintTried_ = false;

    BlockModels& models_;
    ItemIcons& icons_;
    bool slim_ = false;
    Texture2D skin_;
    void loadSkin();  // the default Steve's, from the packs that are on
    const Texture2D* ownSkin_ = nullptr;
public:
    // The skin the arm is drawn in (kept by the caller; null: the plain Steve) and whether its arms are slim: the same the body has (GameSession::selfSkin).
    void setSkin(const Texture2D* skin, bool slim) { ownSkin_ = skin, slim_ = skin != nullptr && slim; }
private:
    ShaderProgram armShader_;
    gl::GLint uProj_ = -1, uLight_ = -1, uSkin_ = -1;
    gl::GLuint armVao_ = 0, armVbo_ = 0;
    std::unordered_map<std::string, HeldModel> heldModels_;  // the last 16, and any drawn in the last five seconds
    std::uint32_t modelsBuilt_ = 0;
    FirstUse<HeldModel> building_;  // (those the card is being read for)
    FirstUse<bool> dialReads_;       // a needle's picture being read, by its model
    std::unordered_set<std::string> dialsRead_;
    std::unordered_map<std::string, std::string> lastDial_;  // item -> its last needle in dialModels_, shown until the next one is read
    std::unordered_map<std::string, HeldModel> dialModels_;  // the compass and clock pictures in use (see modelFor)
};

}  // namespace falcon
