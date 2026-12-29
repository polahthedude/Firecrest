#pragma once

#include "falcon/gfx/shader.hpp"
#include "falcon/gfx/texture.hpp"
#include "falcon/render/camera.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/render/player_body.hpp"
#include "falcon/util/first_use.hpp"

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace falcon {

class ResourceManager;

// How a mob stands and moves this frame.
struct MobPose {
    std::array<double, 3> position{};  // the feet, in world coordinates
    float bodyYaw = 0.0f;              // degrees
    float headYaw = 0.0f;              // the head's turn against the body, degrees
    float headPitch = 0.0f;            // degrees, positive looks down
    float walkPosition = 0.0f;         // the walk cycle and how hard the legs swing (0..1)
    float walkSpeed = 0.0f;
    double ageTicks = 0.0;
    int dragonPhase = 0;             // the dragon's flight phase (its burst: 4 sitting, 3 or 5 landing or taking off), for the neck and tail
    const std::array<float, 2>* dragonHist = nullptr;  // where the dragon has been, y and yaw at the start of each tick (Mob::hist)
    int dragonAge = 0;               // the tick dragonHist is at
    double dragonEggDist = 0.0;      // how far the dragon is from the exit portal's dish
    const struct KeyframeAnimation* animation = nullptr;  // a keyframed animation playing (a warden coming up or digging down), and how far in
    float animationSeconds = 0.0f;
    // An armor stand: its flags (1 small, 4 has arms, 8 no base plate) and the pose of head, body, left arm, right arm, left leg and right leg in degrees (x, y, z); the defaults are what the
    // game gives a stand that was not posed.
    int standFlags = 0;
    std::array<std::array<float, 3>, 6> standPose{{{0, 0, 0}, {0, 0, 0}, {-10, 0, -10}, {-10, 0, 10}, {-1, 0, -1}, {1, 0, 1}}};
    std::array<float, 3> light{1.0f, 1.0f, 1.0f};  // the light colour where the mob stands
    float hurt = 0.0f;   // 0..1: how red the mob is from a blow (it fades in half a second)
    float death = 0.0f;  // ticks since it died (0: alive): it falls over on its side
    float lean = 0.0f;   // degrees tipped forward (a spawner's mob)
    std::array<float, 2> rowing{};  // a boat's left and right oar: how far into their strokes, radians (0: at rest)
    float swell = 0.0f;  // a creeper about to go off: how far its fuse has come, 0..1
    float sizeScale = 1.0f;
    std::array<std::string, 4> armor;
    std::array<std::string, 4> armorTrim;  // the trims on them ("coast/gold", armorTrim)
    std::array<int, 4> armorTint{-1, -1, -1, -1};  // and the dye of leather (0xRRGGBB, or -1)
    std::array<bool, 4> armorFoil{};  // and which of them have the enchantment glint (ItemStack.hasFoil)
    std::string texture;  // in place of the type's own picture ("wolf/wolf_tame", under textures/entity); empty: the type's
    int collarColor = 14, bodyCrack = 0;  // the collar's dye; how cracked wolf armour is (0..3)
    // What goes on from tick to tick (squish, tentacles, wings, the keyframed moments: poseMob), and how far into the tick this frame is.
    const struct MobMotion* motion = nullptr;
    float partial = 0.0f;
    int id = 0;                           // the entity's number (a witch's nose twitches by it)
    bool onGround = true, inWater = true, moving = false;
    bool angry = false;                   // a wolf, bee or enderman after someone, a creaking awake
    bool resting = false;                 // a bat hanging from the ceiling
    bool charging = false;                // a vex on its way to a blow
    bool stung = false, hasEgg = false, laying = false;  // a bee without its sting; a turtle
    bool frozen = false;                  // a creaking that is looked at
    float twitch = 0.0f, tendrils = 0.0f, atChest = 0.0f, dashCooldown = 0.0f;  // ticks since a creaking was hit; a warden that hears something (1..0); ticks a copper golem has stood at a chest; ticks to a camel's next dash
    float tailAngle = 0.62831855f;        // a wolf's (Wolf.getTailAngle)
    std::array<float, 2> sideYaw{}, sidePitch{};  // the wither's right and left head against its body, degrees
    std::string collar;   // a red collar layer on the same model ("wolf/wolf_collar"); empty: none
    bool saddle = false;  // a saddle on (SimpleEquipmentLayer: <model>#saddle with equipment/<model>_saddle/saddle.png)
    float stand = 0.0f;   // a horse rearing, 0..1 (AbstractEquineModel: standAnimation)
    bool riding = false;  // a biped on a mount (HumanoidModel.setupAnim, riding: legs out in front)
    bool sitting = false; // a wolf or cat sitting (WolfModel / FelineModel)  // helmet, chestplate, leggings, boots (item names; empty: none)
    bool sheared = false;    // a shorn sheep: no fleece; a snow golem without its pumpkin; a bogged without its mushrooms
    float stunned = 0.0f, roar = 0.0f;  // a ravager: ticks left of its stun (40) and of its roar (20)
    // A baby: drawn with the game's baby model (<model>_baby, at its own size) and the "_baby" pictures; a type without one is the
    // adult model at sizeScale (a half).
    bool baby = false;
    float spikes = 1.0f, tail = 0.0f;     // a guardian's (1 spikes out; the tail's swing)
    float eyeX = 0.0f, eyeY = 0.0f;       // a guardian's eye, toward the player (GuardianModel.setupAnim)
    float peek = 0.0f;       // a shulker's lid (0 shut .. 1 open)
    int attachFace = 0;      // a shulker's: the side of the block it clings to (0 down .. 5 east)
    bool glowing = false;    // the glowing effect: a white outline seen through walls (the game's entity outline)
    bool outlineOnly = false;  // invisible but glowing: only the outline is drawn
    bool bodyHidden = false;   // invisible: the body model is not drawn, its armour and other layers are (LivingEntityRenderer)
    bool casting = false;
    // What a humanoid does with its weapon: a bow drawn at its target, a crossbow being wound (crossbowTicks of 25) or held loaded, a skeleton's blade raised.
    enum class Aim : std::uint8_t { None, Bow, CrossbowCharge, CrossbowHold, Blade } aim = Aim::None;
    float crossbowTicks = 0.0f;
    float swing = 0.0f;      // a humanoid's arm at a blow or a throw: how far through it is (0..1; 0: not swinging)
    bool dancing = false;
    bool holding = false;    // something in hand (an allay's arms come forward)    // an allay to a jukebox (AllayModel.setupAnim: it sways and spins)    // an illager casting (IllagerModel SPELLCASTING: both arms up and waving)
    float fangs = -1.0f;     // evoker fangs: EvokerFangs.getAnimationProgress (0 to 1 as they snap; below 0 still hidden)
    float upsideDown = 0.0f; // a mob named Dinnerbone or Grumm: its height (0: the right way up)
    float rainbow = -1.0f;   // a sheep named jeb_: ticks into its round of colours (below 0: its own colour)
    int woolColor = 0;       // a sheep's (DyeColor id)
    std::string swirl;       // an energy swirl over the model ("wither/wither_armor", "creeper/creeper_armor"), scrolled by swirlTime (ticks)
    float swirlTime = 0.0f;
    std::string overlay;     // a second picture on the same model, untinted ("iron_golem/iron_golem_crackiness_low"); empty: none
    float attack = 0.0f;     // an iron golem, ravager, hoglin (10 down to 0) or creaking (15 down to 0): ticks left of its blow
    int offerFlower = 0;     // an iron golem: ticks left of holding out a poppy (0: none)
    bool poppy = false;      // a copper golem with one on its antenna
    float lie = 0.0f, lieTail = 0.0f, relax = 0.0f;  // a cat lying down beside its owner (0..1: itself, its tail, its head at ease)
    // A second keyframed animation over the first (a frog's tongue), and a walk cycle (KeyframeAnimation.applyWalk: seconds in, and how much).
    const struct KeyframeAnimation* animation2 = nullptr;
    float animation2Seconds = 0.0f;
    const struct KeyframeAnimation* walkAnimation = nullptr;
    float walkSeconds = 0.0f, walkScale = 0.0f;
    bool inShell = false;   // an armadillo hiding in its shell (ArmadilloModel: the body's own box, legs and tail hidden; the ball shown)
    int horns = 3;          // a goat's horns (1 left, 2 right)
    float crouch = 0.0f;    // a fox stalking (Fox.getCrouchAmount, 0..3)
    bool foxSleeping = false, pouncing = false;
    float sit = 0.0f, lieOnBack = 0.0f, roll = 0.0f;  // a panda's (0..1; roll: ticks into the 32 of it)
    bool eating = false, scared = false, unhappy = false;
    int sneeze = 0;         // a panda's sneeze: ticks into it (0: none)
    std::string body;        // the horse family's body item ("iron_horse_armor", "red_carpet"); empty: none
    int bodyTint = -1;       // its dye (0xRRGGBB, leather horse armour); -1: undyed
    bool chested = false;    // a donkey's, mule's or llama's chest (its model's chest parts are hidden without one)
    std::vector<std::string> layers;  // more pictures over it, in order (VillagerProfessionLayer: "villager/type/plains", the profession, the level badge)
    int parrotPose = 1;      // a parrot's (ParrotModel.Pose): 0 flying, 1 standing, 2 sitting, 3 dancing, 4 on a shoulder
    int tint = -1;           // the model tinted by a dye (its id; -1 none): a tropical fish's base colour
    std::string pattern;     // a tropical fish's pattern picture ("fish/tropical_a_pattern_1") and its dye
    int patternTint = -1;
    bool ropes = false;      // a harnessed happy ghast holding leads (RopesLayer)
    float flap = 0.0f;       // its wings out (ParrotRenderer: (sin(flap) + 1) * flapSpeed)
    float sleepYaw = -1.0f;  // lying in a bed: the turn of the bed's direction (90 south, 0 west, 270 north, 180 east); below 0: standing
};

// The dragon's neck, head and tail bending after its flight curve (EnderDragonModel.setupAnim): `hist` is where the dragon has been,
// y and yaw at the start of each tick in Mob::hist's ring, `age` the tick it is at, `sub` the fraction into it, `flap` the wingbeat in
// radians, `phase` its flight phase (4 sitting, 3 or 5 landing or taking off), `eggDist` how far it is from the exit portal's dish.
// The parts are written in place, as the renderer poses a copy of the model.
void dragonBodyChain(EntityPart& model, const std::array<float, 2>* hist, int age, float sub, float flap, int phase, double eggDist);

// The flames round a burning entity (EntityRenderDispatcher.renderFlame), in blocks across a quad that faces the camera: each layer is 1.4 * scale
// high and 2 * half wide, `y` up from the feet and `z` toward the camera; layers alternate fire_0 and fire_1, every second pair mirrored.
struct FlameLayer {
    float half, y, z;
};
inline std::vector<FlameLayer> flameLayers(float width, float height) {
    std::vector<FlameLayer> out;
    const float scale = width * 1.4f;
    if (!(scale > 0.0f)) return out;
    float remaining = height / scale, half = 0.5f, y = 0.0f, z = 0.3f - static_cast<float>(static_cast<int>(remaining)) * 0.02f;
    for (; remaining > 0.0f && out.size() < 64; remaining -= 0.45f, y += 0.45f, half *= 0.9f, z -= 0.03f) out.push_back({half * scale, y * scale, z * scale});
    return out;
}

// The mobs of a server, drawn from the game's own models (entity-models.json) and pictures (textures/entity): the mob types in the table of mob_renderer.cpp (about fifty of
// them, the ones people meet), each with the model and picture the game gives it, and the way its parts move: a biped swings arms and legs (a zombie holds its arms out), a
// quadruped its four legs, the rest only turn their head. A type that is not in the table is not drawn. A model and its picture are loaded the first time a mob of that type is
// seen.
class MobRenderer {
public:
    // Null (and `error`) when the shader cannot be made.
    [[nodiscard]] static std::unique_ptr<MobRenderer> create(const ResourceManager& resources, const std::filesystem::path& gameDataDir, std::string& error,
                                                             PriorityPool* cardReader = nullptr);
    ~MobRenderer();
    MobRenderer(const MobRenderer&) = delete;
    MobRenderer& operator=(const MobRenderer&) = delete;

    // Whether mobs of this type ("zombie", without the namespace) can be drawn.
    [[nodiscard]] static bool supports(const std::string& type);
    [[nodiscard]] static std::vector<std::string> supportedTypes();
    // The box of a type in blocks (width and depth, height); false for a type that is not in the table.
    [[nodiscard]] static bool sizeOf(const std::string& type, float& width, float& height);
    // Whether a mob of this type can be hit (everything but arrows in the air).
    [[nodiscard]] static bool attackable(const std::string& type);

    // Draws a mob into the frame that was just drawn; `viewProj` is that frame's view and projection, `cam` where its camera is. Nothing happens for a type that is not supported
    // or whose files are missing.
    // `hands` (a biped's): where its arms ended up, to put what it holds there (HandRenderer::renderItemInHand).
    void render(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& type, const MobPose& pose, BodyHands* hands = nullptr);
    // ElderGuardianParticle: the elder guardian's ghost going by before the eyes of who it curses, `age` of the 30 ticks in. `view`: the camera's turn.
    void renderGuardianGhost(const Matrix4f& viewProj, const Matrix4f& view, float age);
    // The outlines of the glowing mobs drawn since the last call, over everything (after the world and the entities, before the hand).
    void renderGlowOutlines(const Matrix4f& viewProj);
    // The flames of a burning entity whose feet are at `position` (its box `width` across, `height` high), the fire pictures' frame by `ageTicks`.
    void renderFlame(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, float width, float height, double ageTicks);
    // An item frame: its wooden frame (the glow one has a different back) with the picture of what is in it, turned by `rotation` eighths of a turn; `position` is where the entity is
    // (the middle of the frame's plane), `yaw` the way it faces (0 is south). `icon` may be null for an empty frame.
    // `iconHalf`: half the picture's side in blocks (a map fills the frame: 0.5, and the frame is the flat map one). `pitch`: -90 for a frame lying on
    // the floor (looking up), 90 for one on a ceiling (yaw 0 then), 0 on a wall.
    void renderItemFrame(const Matrix4f& viewProj, const std::array<double, 3>& cam, bool glow, const std::array<double, 3>& position, float yaw, const Texture2D* icon, int rotation,
                         const std::array<float, 3>& light, double iconHalf = 0.25, float pitch = 0.0f);
    // A painting: the picture ("kebab": textures/painting/kebab.png) on a square of widthBlocks x heightBlocks, its middle at `position`, facing `yaw` (0 is south).
    void renderPainting(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& name, int widthBlocks, int heightBlocks, const std::array<double, 3>& position, float yaw,
                        const std::array<float, 3>& light);

    // Every model and picture let go, to be read again when it is next drawn (other resource packs).
    void letGo();

private:
    MobRenderer() = default;
    struct Loaded {
        bool ok = false;
        EntityPart model;
        EntityPart posed;  // (render: the model as this mob stands. Kept, so that a crowd does not allocate every part of every mob each frame)
        std::optional<EntityPart> wool;  // a sheep's fleece, a second model on top
        std::optional<EntityPart> small;  // an armor stand's small model
        std::optional<EntityPart> eyes, wind;  // a breeze's or creaking's glowing eyes, a breeze's whirl
        std::optional<EntityPart> outer;  // a slime's see-through outer layer
        std::string outerTexture;         // its picture where that is not the core's (a sulfur cube)
        std::optional<EntityPart> clothes;  // a stray's, bogged's, drowned's or frostbite's outer layer (<model>#outer), with its picture
        std::string clothesTexture;
        std::optional<EntityPart> saddle;  // <model>#saddle (horse, donkey, mule, pig)
        std::optional<EntityPart> harness;  // a happy ghast's harness (happy_ghast_harness#main)
        std::optional<EntityPart> ropes;    // and its ropes (happy_ghast_ropes#main); a tropical fish's pattern model (#pattern)
        std::optional<EntityPart> bodyLayer;  // horse_armor#main (a horse), llama#decor (a llama's carpet)
        std::array<std::optional<EntityPart>, 4> armor;  // the model's armour layers (#helmet ... #boots), for the kinds that have them
        std::unique_ptr<Texture2D> texture, woolTexture;
        Image picture, woolPicture;  // (read, and not yet textures)
        char kind = 's';
        float scale = 1.0f;
    };
    Loaded& load(const std::string& type);
    static Loaded read(const std::string& type, const ResourceManager& resources, const std::filesystem::path& dataDir);
    PriorityPool* cardReader_ = nullptr;  // (reads what is first wanted, where there is one; not this one's)
    FirstUse<Loaded> loading_;
    FirstUse<std::optional<Image>> reading_;  // by the path of the picture
    using Pictures = std::map<std::string, std::unique_ptr<Texture2D>>;
    const Texture2D* picture(Pictures& kept, const std::string& key, const std::string& path);  // textures/<path>.png, kept by `key`; null while it is being read, or if there is none

    const ResourceManager* resources_ = nullptr;
    std::filesystem::path dataDir_;
    std::map<std::string, Loaded> loaded_;
    std::optional<EntityPart> wings_, babyWings_;  // elytra, read the first time a mob or stand wears them
    bool wingsTried_ = false;
    Texture2D glint_;  // misc/enchanted_glint_armor, read the first time a mob wears enchanted armour
    bool glintTried_ = false;
    std::map<std::string, std::unique_ptr<Texture2D>> armorTextures_;  // "humanoid/iron" -> its picture (null: none)
    const Texture2D* armorTexture(const std::string& layer, const std::string& material) { return entityTexture("equipment/" + layer + "/" + material); }
    const Texture2D* entityTexture(const std::string& path);  // textures/entity/<path>.png, kept (null: the game has none)
    struct FrameFace {
        std::array<std::array<float, 5>, 4> v;  // x, y, z (in sixteenths, 0..16 across the block the frame is in) and u, v (0..1)
        bool back = false;                      // the picture of the back panel rather than the wood
    };
    struct FrameModel {
        bool tried = false, ok = false;
        std::vector<FrameFace> faces;
        std::unique_ptr<Texture2D> wood, back;
    };
    void loadFrame(FrameModel& frame, bool glow, bool map);
    FrameModel plainFrame_, glowFrame_, plainMapFrame_, glowMapFrame_;
    std::map<std::string, std::unique_ptr<Texture2D>> paintingTextures_;  // by file name; null for one the game does not have
    ShaderProgram shader_;
    struct Glow {
        std::vector<std::array<float, 6>> body;  // the vertices (x, y, z, u, v, shade)
        const Texture2D* texture = nullptr;
    };
    std::vector<Glow> glow_;
    gl::GLint uProj_ = -1, uLight_ = -1, uSkin_ = -1, uTint_ = -1, uHurt_ = -1;
    gl::GLuint vao_ = 0, vbo_ = 0;
};

}  // namespace falcon
