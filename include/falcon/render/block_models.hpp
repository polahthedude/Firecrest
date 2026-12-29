#pragma once

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"
#include "falcon/gfx/mipmaps.hpp"
#include "falcon/gfx/texture_array.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/util/priority_pool.hpp"
#include "falcon/world/block_render.hpp"
#include "falcon/world/item_stack.hpp"
#include "falcon/world/mesher.hpp"

#include <array>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace falcon {
namespace worldgen {
class BiomeRegistry;
}


// How a model is placed in one "display context" (ItemTransform): rotation in degrees, translation in 1/16 block and a
// scale, applied around the middle of the model as translate, rotate (X then Y then Z), scale.
struct DisplayTransform {
    std::array<float, 3> rotation{0.0f, 0.0f, 0.0f};
    std::array<float, 3> translation{0.0f, 0.0f, 0.0f};
    std::array<float, 3> scale{1.0f, 1.0f, 1.0f};
    bool present = false;  // the model (or a parent) says something about this context
};

// What a model file (models/<name>.json) says, with the parent chain merged: the geometry, or for flat items the textures
// of their layers, and how to show it in each display context ("gui", "ground", "fixed", "head", "on_shelf",
// "firstperson_righthand", "firstperson_lefthand", "thirdperson_righthand", "thirdperson_lefthand").
struct ItemModelInfo {
    bool generated = false;      // parent builtin/generated: flat layers made from layer0, layer1, ... textures
    bool builtinEntity = false;  // parent builtin/entity: drawn by code in the game (chests, banners, ...), no geometry here
    std::vector<std::string> layers;  // generated: "item/diamond_pickaxe", ... in layer order
    QuadList quads;                   // baked "elements" (null for generated and entity models)
    std::map<std::string, DisplayTransform> display;
    std::string guiLight = "side";    // "side": lit like a block, "front": flat
    std::string particle;             // the model's particle texture (a stand-in picture for models drawn by code)
    [[nodiscard]] DisplayTransform transform(const std::string& context) const {
        const auto it = display.find(context);
        return it == display.end() ? DisplayTransform{} : it->second;
    }
};

// The block models of the game, read from its assets (through the resource packs in use) and baked on first use:
// blockstates/<block>.json choose a model for a state, models/block/*.json (with parents, element rotation, face
// rotation, tint indices, cull faces) become ModelQuads. Pictures get a layer of one texture array the first time
// something uses them. The baking part needs no OpenGL; uploading does. Safe to call from several threads.
class BlockModels final : public BlockRenderProvider {
public:
    // A block the game draws with a block entity renderer (a chest): the entity model's faces as block quads, each face's piece of the
    // entity picture as a layer of its own ("texture@x,y,w,h"); `post` (3 x 4, row major) takes the model's space (1/16 blocks) into the
    // block's, as the renderer's pose stack does. Null if the model is missing.
    QuadList entityQuads(const std::string& modelKey, const std::string& texture, const std::array<double, 12>& post) const;
    BlockModels(const ResourceManager& resources, const BlockRegistry& registry);
    ~BlockModels() override;

    [[nodiscard]] const StateRender& render(Block block) const override;

    // ---- pictures ----
    [[nodiscard]] int tileSize() const { return tile_; }
    // The layer of a block texture ("ns:block/stone", "block/stone"); a magenta layer if it is missing. "entity/experience/experience_orb#3/4" is cell 3
    // (left to right, then down) of a picture cut into 4 x 4 cells.
    std::uint16_t layerFor(const std::string& texture) const;
    // The same for the main thread mid-game: with FALCON_LOW_MEM a picture not read yet is a layer with nothing to be seen until another thread has read it.
    std::uint16_t layerSoon(const std::string& texture) const;
    // The thread that reads what is first wanted mid-game (FALCON_LOW_MEM; else null: it is read at once). It is gone with this.
    [[nodiscard]] PriorityPool* cardReader() const { return cardReader_.get(); }
    void waitForReader() const;  // until it does nothing (what it reads for others is about to go); a pack's pictures wait and go on after
    [[nodiscard]] std::uint32_t plainColor(std::uint16_t layer) const override { return layer < plain_.size() ? plain_[layer].load(std::memory_order_relaxed) : 0xFFFFFF; }
    [[nodiscard]] std::uint16_t plainLayer() const override { return plainLayer_; }
    [[nodiscard]] RenderType layerType(std::uint16_t layer) const;
    [[nodiscard]] Image layerImage(std::uint16_t layer) const;
    [[nodiscard]] std::size_t layerCount() const;
    // Whether new pictures have been loaded since the last uploadPending().
    [[nodiscard]] bool hasPending() const { return pendingFlag_.load(std::memory_order_acquire); }
    // Main thread, with a GL context: makes the texture array hold every picture loaded so far.
    void uploadPending();
    // Main thread, with a GL context: puts the right frame into every animated picture (fire, water, lava ...) for this moment, `ticks` being game ticks (20 a second).
    void animate(double ticks);
    void bindTextures(unsigned unit) const;
    // Main thread: the Mipmap Levels option (0..4), applied to the array now and whenever it is made again.
    void setMipmapLevels(int levels);
    void setAnisotropy(int samples);
    void setBiomeBlend(int radius) { biomeBlend_ = radius; }  // (the sections must be made again)
    [[nodiscard]] std::size_t gpuBytes() const { return array_.gpuBytes(); }

    // ---- tints ----
    // The colour (0xRRGGBB) a tint source gives at a position. For now one fixed plains-like colour per source;
    // biomes will refine this.
    [[nodiscard]] std::uint32_t tintColor(const StateRender& state, int x, int y, int z) const override;
    [[nodiscard]] std::uint32_t grassColor(double temperature, double downfall) const;
    [[nodiscard]] std::uint32_t foliageColor(double temperature, double downfall) const;
    // Lets tints follow the biomes of the world generator (call before any meshing starts; the registry must outlive this).
    void setBiomes(const worldgen::BiomeRegistry* biomes);
    // The tint colours of each biome, as setBiomes worked them out (empty before): for tools that bake them (ports/wii/tools/bake_wii.cpp).
    struct BiomeColor {
        std::uint32_t grass = 0x91BD59, foliage = 0x77AB2F, dry = 0xAE9F57, water = 0x3F76E4;
        std::uint8_t grassModifier = 0;  // worldgen::GrassColorModifier
    };
    [[nodiscard]] const std::vector<BiomeColor>& biomeColors() const { return biomeColors_; }
    bool fillTints(const std::shared_ptr<const BiomeGrid>* biomes, int originX, int originY, int originZ, TintGrid& out) const override;

    // ---- for item icons and held items ----
    // The quads of a model ("ns:block/stone", "block/oak_stairs_inner") rotated like a blockstate variant.
    [[nodiscard]] QuadList modelQuads(const std::string& model, int xRotation = 0, int yRotation = 0, bool uvlock = false) const;
    // The quads that stand for a block state in a menu: its first variant of every part.
    [[nodiscard]] std::vector<ModelQuad> iconQuads(Block block) const;

    // The model file `name` ("item/diamond_pickaxe", "ns:block/stone") merged with its parents, for item pictures and
    // held items; nullopt if there is no such model.
    [[nodiscard]] std::optional<ItemModelInfo> itemModelInfo(const std::string& name) const;
    // The "particle" picture of a block state's own model ("block/dirt" for grass); "" when it has none.
    [[nodiscard]] std::string particleTexture(Block block) const;
    [[nodiscard]] const ResourceManager& resources() const { return resources_; }
    // Other resource packs are on: the pictures and models that come from somewhere else now are read again, every layer keeping its number. True when
    // what the chunks were built from has changed. ponytail: the grass and leaf colour maps stay as they were until the next world.
    bool reload(const ResourceManager& next);
    void dropRetired() { retired_.clear(); }  // what was baked before it: once no chunk is being built from that any more

    [[nodiscard]] const BlockRegistry& registry() const { return registry_; }
    [[nodiscard]] std::size_t bakedStates() const { return baked_.load(); }

    // ---- block entity data drawn in the chunk (render/block_entity_quads.cpp) ----
    // The (rx, ry, rw, rh) pixels of a picture ("font/ascii") as a layer of its own: the layer, how much of the tile they take (UVs 0..tw,
    // 0..th), and how it draws.
    struct SubRect {
        std::uint16_t layer = 0;
        float tw = 1.0f, th = 1.0f;
        RenderType type = RenderType::Cutout;
    };
    [[nodiscard]] SubRect subRect(const std::string& texture, int rx, int ry, int rw, int rh) const;
    // A banner block's patterns (BannerRenderer.renderPatterns): each (entity/banner/<asset>, dye colour) over the flag, in order.
    // The point and axis (in block units of the cell) the banner's flag turns about (BannerFlagModel's "flag" part: its pivot, its x axis).
    [[nodiscard]] bool bannerFlagPivot(Block block, std::array<double, 3>& pivot, std::array<double, 3>& axis) const;
    [[nodiscard]] std::vector<ExtraQuad> bannerPatternQuads(Block block, const std::vector<std::pair<std::string, std::uint32_t>>& layers) const;

    // ---- block entities caught in a moment (game/game_session_block_anims.cpp) ----
    // What a block entity renderer moves: a chest's lid and lock turned up by `lid` radians (ChestModel), a shulker box's lid risen and turned
    // by `lid` as progress 0..1 (ShulkerBoxModel), a bell's body swung by bellX / bellZ (BellModel), a decorated pot's four sides' pictures
    // (back, left, right, front; "" plain) and its wobble's turns about the middle of its base (DecoratedPotRenderer).
    struct BlockEntityPose {
        float lid = 0.0f;
        float bellX = 0.0f, bellZ = 0.0f;
        std::array<std::string, 4> sherds;
        std::array<double, 3> wobble{};  // x, y, z turns in radians
        std::string skin;                // a player head's picture (addPicture)
        float conduitTime = 0.0f;        // an active conduit: its age in ticks,
        bool conduitHunts = false;       // whether its eye is open,
        double eyeYaw = 0.0, eyePitch = 0.0;  // and the way the player looks (radians): the eye turns to them
    };
    // A picture that is not one of the game's files (a downloaded skin's first 16 rows), for models to use by that name. When there are as many as may be,
    // the one unused for longest that `inUse` does not claim gives up its place (and is named in `gone`); false when they are all in use.
    bool addPicture(const std::string& name, Image image, const std::function<bool(const std::string&)>& inUse, std::string& gone);
    [[nodiscard]] bool hasPicture(const std::string& name) const;
    // The picture a player head in someone's hand, on their head or in a slot is drawn with: empty (the plain head) for any other stack, and until its
    // skin is there. A head seen for the first time is noted by its components: whoever finds skins takes the notes and says which picture is whose.
    [[nodiscard]] std::string headPicture(const ItemStack& stack) const;
    [[nodiscard]] std::vector<std::string> takeHeadsWanted();
    void setHeadPicture(const std::string& components, const std::string& name);
    // Every quad of a block entity block's cell drawn in that pose (in block units of the cell); empty for a block that has no such renderer.
    [[nodiscard]] std::vector<ModelQuad> posedQuads(Block block, const BlockEntityPose& pose) const;

    // An item the game draws with code (the "special" models of items/*.json): its type ("chest", "shield", "copper_golem_statue" ...) with the
    // colour or kind, the picture and the pose the definition names, taken by `at` (the definition's transformation, 3 x 4) into the item's cube.
    // The stack gives a shield's and a banner's colours and patterns, a pot's sherds and a head's skin. Empty for a type that is not known.
    struct SpecialItem {
        std::string type, detail, texture, pose;
        std::array<double, 12> at{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    };
    [[nodiscard]] std::vector<ExtraQuad> specialItemQuads(const SpecialItem& item, const ItemStack* stack) const;

private:
    struct RawModel;
    struct VariantSpec {
        std::string model;
        int x = 0, y = 0, weight = 1;
        bool uvlock = false;
    };
    struct PartSpec {
        // Empty: always. Otherwise the part applies when the condition matches the state.
        std::shared_ptr<nlohmann::json> when;
        std::vector<VariantSpec> variants;
    };
    struct BlockStateSpec {
        bool multipart = false;
        std::vector<std::pair<std::string, std::vector<VariantSpec>>> variants;  // "facing=north,half=top" -> models
        std::vector<PartSpec> parts;
        bool found = false;
    };

    const StateRender* bake(Block block) const;
    const BlockStateSpec& blockState(const std::string& blockName) const;
    std::shared_ptr<const RawModel> loadModel(const std::string& name) const;
    QuadList bakeModel(const std::string& name, int x, int y, bool uvlock) const;
    bool blockEntityParts(const BlockType& type, Block block, StateRender& out, const BlockEntityPose* pose = nullptr) const;
    struct PartPose {
        std::array<float, 3> offset, rotation;
        std::string texture;
    };
    using PartAdjust = std::function<void(const std::string& name, PartPose& pose)>;
    static void headAtRest(const std::string& name, PartPose& pose);
    [[nodiscard]] std::pair<int, int> entityTextureSize(const std::string& texture) const;
    // A block picture's width and height from its PNG header (cached; -1 when it cannot be read).
    [[nodiscard]] std::pair<int, int> blockTextureSize(const std::string& texture) const;
    mutable std::unordered_map<std::string, std::pair<int, int>> blockTextureSizes_;
    mutable std::mutex blockTextureSizeMutex_;
    [[nodiscard]] const EntityPart* entityModel(const std::string& modelKey) const;  // (read once, kept)
    void appendEntityQuads(const EntityPart& part, const std::string& texture, const std::array<double, 12>& parent, const PartAdjust* adjust, std::vector<ModelQuad>& out) const;
    mutable std::unordered_map<std::string, std::optional<EntityPart>> entityModels_;
    mutable std::unordered_map<std::string, std::pair<int, int>> entityTextureSizes_;  // entity picture -> its width and height
    bool matchesWhen(const nlohmann::json& when, Block block) const;
    bool matchesKey(const std::string& key, Block block) const;

    ResourceManager resources_;
    const BlockRegistry& registry_;
    int tile_ = 16;

    // Baked states: one slot per state id; filled lazily under bakeMutex_.
    mutable std::mutex bakeMutex_;
    mutable std::unique_ptr<std::atomic<const StateRender*>[]> slots_;
    mutable std::vector<std::unique_ptr<StateRender>> owned_;
    std::vector<std::unique_ptr<StateRender>> retired_;  // what was baked before the last change of packs
    mutable std::atomic<std::size_t> baked_{0};
    mutable std::unordered_map<std::string, BlockStateSpec> blockStates_;
    mutable std::unordered_map<std::string, std::shared_ptr<const RawModel>> rawModels_;
    mutable std::unordered_map<std::string, QuadList> bakedModels_;

    // Pictures.
    mutable std::mutex textureMutex_;
    mutable std::unordered_map<std::string, std::uint16_t> layerOf_;
    struct Picture {
        Image image;
        std::uint64_t used = 0;
    };
    mutable std::unordered_map<std::string, Picture> pictures_;  // (addPicture)
    mutable std::uint64_t pictureUses_ = 0;
    mutable std::unordered_map<std::string, std::string> heads_;  // (headPicture: by the stack's components)
    mutable std::vector<std::string> headsWanted_;
    mutable std::vector<std::vector<Image>> layerMips_;  // per layer: its picture, and its mip chain made the way the game makes it
    mutable std::vector<RenderType> layerTypes_;
    mutable std::array<std::atomic<std::uint32_t>, 4096> plain_{};  // each layer's average colour (read by the meshers without the lock)
    std::uint16_t plainLayer_ = 0;
    std::size_t nextAnimation_ = 0, animationsLeft_ = 0;  // (animate)
    std::uint64_t animatedTick_ = 0;
    mutable std::size_t uploaded_ = 0;
    mutable std::vector<std::uint16_t> replaced_;  // layers below uploaded_ whose picture is another now
    // A picture that is a strip of frames (the .mcmeta animation): each frame with its mip levels, the order they play in and for how many ticks each.
    struct Animation {
        std::uint16_t layer = 0;
        std::vector<std::vector<Image>> frames;
        std::vector<int> order, ticks;
        int total = 0;
        int shown = -1;
    };
    mutable std::vector<Animation> animations_;
    // A layer ready to be put among the others. readLayer needs no lock (the card is slow, and the frame waited for it); `own`: the picture of addPicture() it is a piece of.
    struct Layer {
        std::vector<Image> mips;
        RenderType kind = RenderType::Opaque;
        Animation animation;  // (no frames: none)
    };
    Layer readLayer(const std::string& name, const Image* own, int tile) const;
    std::uint16_t putLayer(const std::string& name, Layer made, int replace) const;  // (under textureMutex_) a new layer, or that one another picture
    std::uint16_t makeLayer(const std::string& name, int replace) const;             // (under textureMutex_) both
    // Reads it with the lock let go of, and again if the packs or pictures changed meanwhile.
    Layer readUnlocked(const std::string& name, std::unique_lock<std::mutex>& lock) const;
    mutable std::unordered_set<std::string> soon_;  // (layerSoon: layers whose picture has not been read)
    void readSoon() const;  // (the card reader: one of soon_ after the other)
    mutable std::atomic<bool> readingHeld_{false};
    mutable std::uint64_t picturesChanged_ = 0;  // (reload, addPicture)
    mutable std::atomic<bool> pendingFlag_{false};
    TextureArray2D array_;
    int arrayCapacity_ = 0;
    int mipmapLevels_ = 4;

    Image grassMap_, foliageMap_, dryFoliageMap_;
    bool mapsDropped_ = false;
    std::uint32_t plainsGrass_ = 0, plainsFoliage_ = 0, dryFoliage_ = 0xAE9F57;  // (where no biomes are known)
    int anisotropy_ = 1;
    std::atomic<int> biomeBlend_{2};
    std::vector<BiomeColor> biomeColors_;  // by biome id; empty: no biomes, plains colours everywhere
    std::unique_ptr<PriorityPool> cardReader_;  // (last: its thread ends before what it fills is gone)
};

[[nodiscard]] TintSource tintSourceOf(const std::string& blockName);

}  // namespace falcon
