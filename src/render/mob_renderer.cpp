#include "falcon/render/mob_renderer.hpp"
#include "falcon/render/keyframe_animation.hpp"
#include "falcon/render/mob_pose.hpp"
#include "falcon/world/mob_motion.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/assets/resource_manager.hpp"

#include "entity_draw.hpp"

#include <functional>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace falcon {

namespace {

using namespace entity_draw;

// What the game gives each type of mob: the model (entity-models.json, "ns:<model>#main"), the picture (textures/entity/<texture>.png), how its parts move (a: a biped that
// holds its arms out, as a zombie does; b: a biped; q: a quadruped; s: only the head turns; B: a boat; H: a cushion; A: an arrow, which flies pointing the way it goes), the size it is drawn at (on top of the model's own root scale: entity-models.json has the game's baked scaling in it, a ghast's
// 4.5, a husk's 1.0625 ...) and the size of its box (what
// can be hit). Every row was checked against the game's own files.
struct MobSpec {
    const char* type;
    const char* model;
    const char* texture;
    char kind;
    float scale;
    float width;
    float height;
};

constexpr MobSpec kMobs[] = {
    {"zombie", "zombie", "zombie/zombie", 'a', 1.0f, 0.6f, 1.95f},
    {"husk", "husk", "zombie/husk", 'a', 1.0f, 0.6f, 1.95f},
    {"drowned", "drowned", "zombie/drowned", 'a', 1.0f, 0.6f, 1.95f},
    {"frostbite", "frostbite", "zombie/frostbite", 'a', 1.0f, 0.6f, 1.95f},
    {"zombified_piglin", "zombified_piglin", "piglin/zombified_piglin", 'a', 1.0f, 0.6f, 1.95f},
    {"zombie_villager", "zombie_villager", "zombie_villager/zombie_villager", 'a', 1.0f, 0.6f, 1.95f},
    {"skeleton", "skeleton", "skeleton/skeleton", 'b', 1.0f, 0.6f, 1.99f},
    {"stray", "stray", "skeleton/stray", 'b', 1.0f, 0.6f, 1.99f},
    {"bogged", "bogged", "skeleton/bogged", 'b', 1.0f, 0.6f, 1.99f},
    {"parched", "parched", "skeleton/parched", 'b', 1.0f, 0.6f, 1.99f},
    {"wither_skeleton", "wither_skeleton", "skeleton/wither_skeleton", 'b', 1.0f, 0.7f, 2.4f},
    {"piglin", "piglin", "piglin/piglin", 'b', 1.0f, 0.6f, 1.95f},
    {"piglin_brute", "piglin_brute", "piglin/piglin_brute", 'b', 1.0f, 0.6f, 1.95f},
    {"enderman", "enderman", "enderman/enderman", 'b', 1.0f, 0.6f, 2.9f},
    {"villager", "villager", "villager/villager", 'b', 1.0f, 0.6f, 1.95f},
    {"wandering_trader", "wandering_trader", "wandering_trader/wandering_trader", 'b', 1.0f, 0.6f, 1.95f},
    {"pillager", "pillager", "illager/pillager", 'b', 1.0f, 0.6f, 1.95f},
    {"vindicator", "vindicator", "illager/vindicator", 'b', 1.0f, 0.6f, 1.95f},
    {"evoker", "evoker", "illager/evoker", 'b', 1.0f, 0.6f, 1.95f},
    {"illusioner", "illusioner", "illager/illusioner", 'b', 1.0f, 0.6f, 1.95f},
    {"witch", "witch", "witch/witch", 'b', 1.0f, 0.6f, 1.95f},
    {"iron_golem", "iron_golem", "iron_golem/iron_golem", 'b', 1.0f, 1.4f, 2.7f},
    {"creeper", "creeper", "creeper/creeper", 'q', 1.0f, 0.6f, 1.7f},
    {"pig", "pig", "pig/pig_temperate", 'q', 1.0f, 0.9f, 0.9f},
    {"cow", "cow", "cow/cow_temperate", 'q', 1.0f, 0.9f, 1.4f},
    {"mooshroom", "mooshroom", "cow/mooshroom_red", 'q', 1.0f, 0.9f, 1.4f},
    {"sheep", "sheep", "sheep/sheep", 'q', 1.0f, 0.9f, 1.3f},
    {"wolf", "wolf", "wolf/wolf", 'q', 1.0f, 0.6f, 0.85f},
    {"horse", "horse", "horse/horse_brown", 'q', 1.0f, 1.3964844f, 1.6f},
    {"donkey", "donkey", "horse/donkey", 'q', 1.0f, 1.3964844f, 1.5f},
    {"mule", "mule", "horse/mule", 'q', 1.0f, 1.3964844f, 1.6f},
    {"goat", "goat", "goat/goat", 'q', 1.0f, 0.9f, 1.3f},
    {"fox", "fox", "fox/fox", 'q', 1.0f, 0.6f, 0.7f},
    {"ocelot", "ocelot", "cat/ocelot", 'q', 1.0f, 0.6f, 0.7f},
    {"cat", "cat", "cat/cat_tabby", 'q', 1.0f, 0.6f, 0.7f},
    {"llama", "llama", "llama/llama_brown", 'q', 1.0f, 0.9f, 1.87f},
    {"trader_llama", "llama", "llama/llama_brown", 'q', 1.0f, 0.9f, 1.87f},
    {"polar_bear", "polar_bear", "bear/polarbear", 'q', 1.0f, 1.4f, 1.4f},
    {"panda", "panda", "panda/panda", 'q', 1.0f, 1.3f, 1.25f},
    {"hoglin", "hoglin", "hoglin/hoglin", 'q', 1.0f, 1.3964844f, 1.4f},
    {"zoglin", "zoglin", "hoglin/zoglin", 'q', 1.0f, 1.3964844f, 1.4f},
    {"guardian", "guardian", "guardian/guardian", 's', 1.0f, 0.85f, 0.85f},
    {"wither", "wither", "wither/wither", 's', 2.0f, 0.9f, 3.5f},
    {"breeze", "breeze", "breeze/breeze", 's', 1.0f, 0.6f, 1.77f},
    {"creaking", "creaking", "creaking/creaking", 's', 1.0f, 0.9f, 2.7f},
    {"allay", "allay", "allay/allay", 's', 1.0f, 0.35f, 0.6f},
    {"elder_guardian", "elder_guardian", "guardian/guardian_elder", 's', 1.0f, 1.9975f, 1.9975f},
    {"vex", "vex", "illager/vex", 's', 1.0f, 0.4f, 0.8f},
    {"shulker", "shulker", "shulker/shulker", 's', 1.0f, 1.0f, 1.0f},
    {"ravager", "ravager", "illager/ravager", 'q', 1.0f, 1.95f, 2.2f},
    {"camel", "camel", "camel/camel", 's', 1.0f, 1.7f, 2.375f},
    {"camel_husk", "camel", "camel/camel_husk", 's', 1.0f, 1.7f, 2.375f},
    {"leash_knot", "leash_knot", "lead_knot/lead_knot", 's', 1.0f, 0.375f, 0.5f},
    {"chicken", "chicken", "chicken/chicken_temperate", 'b', 1.0f, 0.4f, 0.7f},
    {"rabbit", "rabbit", "rabbit/rabbit_brown", 's', 1.0f, 0.49f, 0.6f},
    {"spider", "spider", "spider/spider", 's', 1.0f, 1.4f, 0.9f},
    {"cave_spider", "cave_spider", "spider/cave_spider", 's', 1.0f, 0.7f, 0.5f},
    {"bat", "bat", "bat/bat", 's', 1.0f, 0.5f, 0.9f},
    {"blaze", "blaze", "blaze/blaze", 's', 1.0f, 0.6f, 1.8f},
    {"ghast", "ghast", "ghast/ghast", 's', 1.0f, 4.0f, 4.0f},
    {"snow_golem", "snow_golem", "snow_golem/snow_golem", 's', 1.0f, 0.7f, 1.9f},
    {"copper_golem", "copper_golem", "copper_golem/copper_golem", 's', 1.0f, 0.49f, 0.98f},
    {"silverfish", "silverfish", "silverfish/silverfish", 's', 1.0f, 0.4f, 0.3f},
    {"endermite", "endermite", "endermite/endermite", 's', 1.0f, 0.4f, 0.3f},
    {"slime", "slime", "slime/slime", 's', 1.0f, 2.04f, 2.04f},
    {"magma_cube", "magma_cube", "slime/magmacube", 's', 1.0f, 2.04f, 2.04f},
    // (the core; its shell and the shell's picture are read below, and a block inside takes the core's place)
    {"sulfur_cube", "sulfur_cube", "sulfur_cube/sulfur_cube_inner", 's', 0.5f, 2.04f, 2.04f},
    {"sulfur_cube_small", "sulfur_cube_small", "sulfur_cube/sulfur_cube_inner_small", 's', 1.0f, 2.04f, 2.04f},
    {"squid", "squid", "squid/squid", 's', 1.0f, 0.8f, 0.8f},
    {"turtle", "turtle", "turtle/turtle", 's', 1.0f, 1.2f, 0.4f},
    {"parrot", "parrot", "parrot/parrot_red_blue", 's', 1.0f, 0.5f, 0.9f},
    {"bee", "bee", "bee/bee", 's', 1.0f, 0.55f, 0.5f},
    {"strider", "strider", "strider/strider", 's', 1.0f, 0.9f, 1.7f},
    {"phantom", "phantom", "phantom/phantom", 's', 1.0f, 0.9f, 0.5f},
    {"warden", "warden", "warden/warden", 's', 1.0f, 0.9f, 2.9f},
    {"frog", "frog", "frog/frog_temperate", 's', 1.0f, 0.5f, 0.5f},
    {"tadpole", "tadpole", "tadpole/tadpole", 's', 1.0f, 0.4f, 0.3f},
    {"axolotl", "axolotl", "axolotl/axolotl_lucy", 's', 1.0f, 0.75f, 0.42f},
    {"armadillo", "armadillo", "armadillo/armadillo", 's', 1.0f, 0.7f, 0.65f},  // (keyframed walk: MobRenderer::render)
    {"sniffer", "sniffer", "sniffer/sniffer", 's', 1.0f, 1.9f, 1.75f},
    {"dolphin", "dolphin", "dolphin/dolphin", 's', 1.0f, 0.9f, 0.6f},
    {"nautilus", "nautilus", "nautilus/nautilus", 's', 1.0f, 0.875f, 0.95f},
    {"zombie_nautilus", "zombie_nautilus", "nautilus/zombie_nautilus", 's', 1.0f, 0.875f, 0.95f},
    {"zombie_nautilus_coral", "zombie_nautilus_coral", "nautilus/zombie_nautilus_coral", 's', 1.0f, 0.875f, 0.95f},  // (the warm oceans')
    {"cod", "cod", "fish/cod", 's', 1.0f, 0.5f, 0.3f},
    {"salmon", "salmon", "fish/salmon", 's', 1.0f, 0.7f, 0.4f},
    {"pufferfish", "pufferfish_big", "fish/pufferfish", 's', 1.0f, 0.7f, 0.7f},
    {"pufferfish_small", "pufferfish_small", "fish/pufferfish", 's', 1.0f, 0.35f, 0.35f},  // (a pufferfish not puffed up, and half puffed)
    {"pufferfish_medium", "pufferfish_medium", "fish/pufferfish", 's', 1.0f, 0.49f, 0.49f},
    {"tropical_fish", "tropical_fish_small", "fish/tropical_a", 's', 1.0f, 0.5f, 0.4f},
    {"tropical_fish_large", "tropical_fish_large", "fish/tropical_b", 's', 1.0f, 0.5f, 0.4f},  // (the large shape: TropicalFishRenderer)
    {"glow_squid", "glow_squid", "squid/glow_squid", 's', 1.0f, 0.8f, 0.8f},
    {"happy_ghast", "happy_ghast", "ghast/happy_ghast", 's', 1.0f, 4.0f, 4.0f},
    {"zombie_horse", "zombie_horse", "horse/horse_zombie", 'q', 1.0f, 1.3964844f, 1.6f},
    {"skeleton_horse", "skeleton_horse", "horse/horse_skeleton", 'q', 1.0f, 1.3964844f, 1.6f},
    {"oak_boat", "boat/oak", "boat/oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"oak_chest_boat", "chest_boat/oak", "chest_boat/oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"spruce_boat", "boat/spruce", "boat/spruce", 'B', 1.0f, 1.375f, 0.5625f},
    {"spruce_chest_boat", "chest_boat/spruce", "chest_boat/spruce", 'B', 1.0f, 1.375f, 0.5625f},
    {"birch_boat", "boat/birch", "boat/birch", 'B', 1.0f, 1.375f, 0.5625f},
    {"birch_chest_boat", "chest_boat/birch", "chest_boat/birch", 'B', 1.0f, 1.375f, 0.5625f},
    {"jungle_boat", "boat/jungle", "boat/jungle", 'B', 1.0f, 1.375f, 0.5625f},
    {"jungle_chest_boat", "chest_boat/jungle", "chest_boat/jungle", 'B', 1.0f, 1.375f, 0.5625f},
    {"acacia_boat", "boat/acacia", "boat/acacia", 'B', 1.0f, 1.375f, 0.5625f},
    {"acacia_chest_boat", "chest_boat/acacia", "chest_boat/acacia", 'B', 1.0f, 1.375f, 0.5625f},
    {"dark_oak_boat", "boat/dark_oak", "boat/dark_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"dark_oak_chest_boat", "chest_boat/dark_oak", "chest_boat/dark_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"mangrove_boat", "boat/mangrove", "boat/mangrove", 'B', 1.0f, 1.375f, 0.5625f},
    {"mangrove_chest_boat", "chest_boat/mangrove", "chest_boat/mangrove", 'B', 1.0f, 1.375f, 0.5625f},
    {"cherry_boat", "boat/cherry", "boat/cherry", 'B', 1.0f, 1.375f, 0.5625f},
    {"cherry_chest_boat", "chest_boat/cherry", "chest_boat/cherry", 'B', 1.0f, 1.375f, 0.5625f},
    {"pale_oak_boat", "boat/pale_oak", "boat/pale_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"pale_oak_chest_boat", "chest_boat/pale_oak", "chest_boat/pale_oak", 'B', 1.0f, 1.375f, 0.5625f},
    {"poplar_boat", "boat/poplar", "boat/poplar", 'B', 1.0f, 1.375f, 0.5625f},
    {"poplar_chest_boat", "chest_boat/poplar", "chest_boat/poplar", 'B', 1.0f, 1.375f, 0.5625f},
    {"bamboo_raft", "boat/bamboo", "boat/bamboo", 'B', 1.0f, 1.375f, 0.5625f},
    {"bamboo_chest_raft", "chest_boat/bamboo", "chest_boat/bamboo", 'B', 1.0f, 1.375f, 0.5625f},
    {"minecart", "minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"chest_minecart", "chest_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"furnace_minecart", "furnace_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"hopper_minecart", "hopper_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"tnt_minecart", "tnt_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"spawner_minecart", "spawner_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"command_block_minecart", "command_block_minecart", "minecart/minecart", 'M', 1.0f, 0.98f, 0.7f},
    {"white_cushion", "cushion", "cushion/white_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"orange_cushion", "cushion", "cushion/orange_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"magenta_cushion", "cushion", "cushion/magenta_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"light_blue_cushion", "cushion", "cushion/light_blue_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"yellow_cushion", "cushion", "cushion/yellow_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"lime_cushion", "cushion", "cushion/lime_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"pink_cushion", "cushion", "cushion/pink_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"gray_cushion", "cushion", "cushion/gray_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"light_gray_cushion", "cushion", "cushion/light_gray_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"cyan_cushion", "cushion", "cushion/cyan_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"purple_cushion", "cushion", "cushion/purple_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"blue_cushion", "cushion", "cushion/blue_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"brown_cushion", "cushion", "cushion/brown_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"green_cushion", "cushion", "cushion/green_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"red_cushion", "cushion", "cushion/red_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"black_cushion", "cushion", "cushion/black_cushion", 'H', 1.0f, 1.0f, 0.25f},
    {"armor_stand", "armor_stand", "armorstand/armorstand", 'S', 1.0f, 0.5f, 1.975f},
    {"ender_dragon", "ender_dragon", "enderdragon/dragon", 'D', 1.0f, 16.0f, 8.0f},
    {"end_crystal", "end_crystal", "end_crystal/end_crystal", 'C', 1.0f, 2.0f, 2.0f},
    {"arrow", "arrow", "projectiles/arrow", 'A', 1.0f, 0.5f, 0.5f},
    {"spectral_arrow", "arrow", "projectiles/arrow_spectral", 'A', 1.0f, 0.5f, 0.5f},
    {"thrown_trident", "trident", "trident/trident", 'T', 1.0f, 0.5f, 0.5f},
    {"llama_spit", "llama_spit", "llama/llama_spit", 'A', 1.0f, 0.25f, 0.25f},
    {"wither_skull", "wither_skull", "wither/wither", 'K', 1.0f, 0.3125f, 0.3125f},
    {"evoker_fangs", "evoker_fangs", "illager/evoker_fangs", 'F', 1.0f, 0.5f, 0.8f},
};

const MobSpec* specOf(const std::string& type) {
    static const std::unordered_map<std::string_view, const MobSpec*> byType = [] {  // (asked several times a frame for each mob)
        std::unordered_map<std::string_view, const MobSpec*> out;
        for (const MobSpec& spec : kMobs) out.emplace(spec.type, &spec);
        return out;
    }();
    const auto it = byType.find(type);
    return it == byType.end() ? nullptr : it->second;
}

// A layer of a model (a sheep's fleece) follows the limbs of the body: every part takes the pose of the part of the same name.
void copyPose(EntityPart& dst, EntityPart& whole) {
    for (EntityPart& part : dst.children) {
        const EntityPart* src = whole.find(part.name);
        if (src == nullptr) src = whole.findDeep(part.name);
        if (src != nullptr) {
            part.offset = src->offset;
            part.rotation = src->rotation;
            part.scale = src->scale;
        }
        copyPose(part, whole);  // (nested parts too: a horse's head in its head_parts)
    }
}

// DonkeyModel / LlamaModel: the chest parts show only on a chested one.
void dropChests(EntityPart& part) {
    std::erase_if(part.children, [](const EntityPart& c) { return c.name == "left_chest" || c.name == "right_chest"; });
    for (EntityPart& c : part.children) dropChests(c);
}

}  // namespace

bool MobRenderer::supports(const std::string& type) { return specOf(type) != nullptr; }

bool MobRenderer::sizeOf(const std::string& type, float& width, float& height) {
    const MobSpec* spec = specOf(type);
    if (spec == nullptr) return false;
    width = spec->width;
    height = spec->height;
    return true;
}

bool MobRenderer::attackable(const std::string& type) {
    const MobSpec* spec = specOf(type);
    return spec != nullptr && spec->kind != 'A' && spec->kind != 'T';  // (an arrow in the air is not something to hit)
}

std::vector<std::string> MobRenderer::supportedTypes() {
    std::vector<std::string> out;
    for (const MobSpec& spec : kMobs) out.emplace_back(spec.type);
    return out;
}

std::unique_ptr<MobRenderer> MobRenderer::create(const ResourceManager& resources, const std::filesystem::path& gameDataDir, std::string&, PriorityPool* cardReader) {
    auto out = std::unique_ptr<MobRenderer>(new MobRenderer());
    out->resources_ = &resources;
    out->dataDir_ = gameDataDir;
    out->cardReader_ = cardReader;
    out->shader_ = ShaderProgram("mob", kVertex, kFragment);
    out->shader_.use();
    gl::Uniform1f(out->shader_.uniform(entity_draw::kFaces), 1.0f);  // (every list drawn with it is faces)
    out->uProj_ = out->shader_.uniform("uProj");
    out->uLight_ = out->shader_.uniform("uLight");
    out->uSkin_ = out->shader_.uniform("uSkin");
    out->uTint_ = out->shader_.uniform("uTint");
    out->uHurt_ = out->shader_.uniform("uHurt");
    gl::GenVertexArrays(1, &out->vao_);
    gl::GenBuffers(1, &out->vbo_);
    gl::BindVertexArray(out->vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, out->vbo_);
    gl::EnableVertexAttribArray(0);
    gl::VertexAttribPointer(0, 3, gl::FLOAT, 0, sizeof(Vertex), nullptr);
    gl::EnableVertexAttribArray(1);
    gl::VertexAttribPointer(1, 2, gl::FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(3 * sizeof(float)));
    gl::EnableVertexAttribArray(2);
    gl::VertexAttribPointer(2, 1, gl::FLOAT, 0, sizeof(Vertex), reinterpret_cast<const void*>(5 * sizeof(float)));
    gl::BindVertexArray(0);
    return out;
}

void MobRenderer::letGo() {
    glow_.clear();  // (it points at the pictures)
    loading_.clear(), reading_.clear();
    loaded_.clear(), armorTextures_.clear(), paintingTextures_.clear();
    wings_.reset(), babyWings_.reset(), wingsTried_ = false;
    glint_ = {}, glintTried_ = false;
    plainFrame_ = {}, glowFrame_ = {}, plainMapFrame_ = {}, glowMapFrame_ = {};
}

void MobRenderer::renderGuardianGhost(const Matrix4f& viewProj, const Matrix4f& view, float age) {
    Loaded& loaded = load("elder_guardian");
    const float t = age / 30.0f;
    const float alpha = 0.05f + 0.5f * std::sin(t * kPi);
    if (!loaded.ok || !loaded.texture || alpha <= 0.0f) return;
    Xf camera;  // (the view's turn undone: the ghost hangs before the eyes whichever way they look)
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) camera.m[i][j] = static_cast<double>(view.m[static_cast<std::size_t>(i * 4 + j)]);
    }
    constexpr double k = 0.42553192;
    const Xf place = mul(mul(camera, rotX((60.0 - 150.0 * static_cast<double>(t)) * static_cast<double>(kDegrees))), mul(scaling({k, -k, -k}), translation({0.0, -0.56, 3.5})));
    std::vector<Vertex> vertices;
    collect(loaded.model, Xf{}, place, {true, true, true, true, true, true, true}, vertices);
    if (vertices.empty()) return;
    for (Vertex& v : vertices) v.shade = alpha;  // ponytail: unshaded (uShadeIsAlpha takes the shade's place)
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthFunc(gl::LEQUAL);
    gl::DepthMask(1);  // (its near side hides its far side, as entityTranslucent does)
    gl::Disable(gl::CULL_FACE);
    gl::Enable(gl::BLEND);
    gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    gl::Uniform4f(shader_.uniform("uFog"), 0.0f, 0.0f, 0.0f, 0.0f);
    gl::Uniform1f(shader_.uniform("uShadeIsAlpha"), 1.0f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    loaded.texture->bind(0);
    gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(vertices.size() * sizeof(Vertex)), vertices.data(), gl::STREAM_DRAW);
    gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(vertices.size()));
    gl::Uniform1f(shader_.uniform("uShadeIsAlpha"), 0.0f);
    gl::Disable(gl::BLEND);
    gl::BindVertexArray(0);
}

// The entity outline (LevelRenderer's entity_outline pass): what glows is seen as a white edge round its shape, through walls, and nothing
// inside it. Every glowing body is first drawn into the depth at the very front with no colour (depth range 0), then in white moved two
// pixels eight ways round: the white only passes the depth test outside the shapes, as an edge. ponytail: a hard two-pixel edge, not the
// game's blurred one; the depth is left at the front there, so this is the last thing in the world drawn before the hand.
void MobRenderer::renderGlowOutlines(const Matrix4f& viewProj) {
    if (glow_.empty()) return;
    std::vector<Glow> glow = std::move(glow_);
    glow_.clear();
    const Texture2D* white = entityTexture("block/white_concrete");
    if (white == nullptr) return;
    gl::GLint viewport[4] = {0, 0, 1, 1};
    gl::GetIntegerv(gl::VIEWPORT, viewport);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform1f(uHurt_, 0.0f);
    gl::Uniform4f(shader_.uniform("uFog"), 0.0f, 0.0f, 0.0f, 0.0f);
    gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    gl::Enable(gl::DEPTH_TEST);
    gl::DepthRange(0.0, 0.0);
    const auto draw = [&](const std::vector<std::array<float, 6>>& list, const Texture2D& texture) {
        texture.bind(0);
        gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(list[0])), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    gl::DepthFunc(gl::ALWAYS);
    gl::ColorMask(0, 0, 0, 0);
    for (const Glow& g : glow) draw(g.body, *g.texture);
    gl::ColorMask(1, 1, 1, 1);
    gl::DepthFunc(gl::LESS);
    for (Glow& g : glow) {
        for (auto& v : g.body) v[5] = 1.0f;
    }
    for (int k = 0; k < 8; ++k) {  // (each body moved two pixels on the screen, eight ways round: x_clip += offset * w_clip)
        static constexpr int kOx[8] = {1, -1, 0, 0, 1, 1, -1, -1}, kOy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
        const float ox = 2.0f * 2.0f / static_cast<float>(std::max(viewport[2], 1)) * static_cast<float>(kOx[k]) * (k >= 4 ? 0.7071f : 1.0f);
        const float oy = 2.0f * 2.0f / static_cast<float>(std::max(viewport[3], 1)) * static_cast<float>(kOy[k]) * (k >= 4 ? 0.7071f : 1.0f);
        Matrix4f shifted = viewProj;
        for (int c = 0; c < 4; ++c) {
            shifted.m[static_cast<std::size_t>(c * 4)] += ox * viewProj.m[static_cast<std::size_t>(c * 4 + 3)];
            shifted.m[static_cast<std::size_t>(c * 4 + 1)] += oy * viewProj.m[static_cast<std::size_t>(c * 4 + 3)];
        }
        gl::UniformMatrix4fv(uProj_, 1, 0, shifted.m.data());
        for (const Glow& g : glow) draw(g.body, *white);
    }
    gl::DepthRange(0.0, 1.0);
    gl::BindVertexArray(0);
}

MobRenderer::~MobRenderer() {
    if (vao_ != 0) gl::DeleteVertexArrays(1, &vao_);
    if (vbo_ != 0) gl::DeleteBuffers(1, &vbo_);
}

// The model and the picture of a type, read the first time one is wanted (a type whose files are missing is remembered as not drawable). On a
// console the mob is drawn some frames later, when another thread has read them.
MobRenderer::Loaded& MobRenderer::load(const std::string& type) {
    static Loaded none;
    if (const auto found = loaded_.find(type); found != loaded_.end()) return found->second;
    std::optional<Loaded> made = loading_.take(cardReader_, type, [type, resources = resources_, dataDir = dataDir_] { return read(type, *resources, dataDir); });
    if (!made) return none;
    const auto texture = [](Image& picture) {
        const Image image = std::exchange(picture, {});
        return image.empty() ? nullptr : std::make_unique<Texture2D>(image, FilterMode::Nearest);
    };
    made->texture = texture(made->picture);
    made->woolTexture = texture(made->woolPicture);
    return loaded_.emplace(type, std::move(*made)).first->second;
}

MobRenderer::Loaded MobRenderer::read(const std::string& type, const ResourceManager& resources, const std::filesystem::path& dataDir) {
    Loaded entry;
    const bool baby = type.ends_with("#baby");  // (the baby model: "<type>#baby")
    const std::string base = baby ? type.substr(0, type.size() - 5) : type;
    const MobSpec* spec = specOf(base);
    if (spec == nullptr) return entry;
    const std::string modelName = std::string(spec->model) + (baby ? "_baby" : "");
    std::string error;
    auto model = loadEntityModel(dataDir, "minecraft:" + modelName + (type.starts_with("sulfur_cube") ? "#inner" : "#main"), error);
    if (!model) return entry;
    const auto bytes = resources.readBytes(ResourceLocation("minecraft", std::string("textures/entity/") + spec->texture + (baby ? "_baby" : "") + ".png"));
    auto image = bytes ? decodePng(*bytes) : std::nullopt;
    if (!image || image->empty()) return entry;
    entry.model = std::move(*model);
    entry.picture = std::move(*image);
    entry.kind = spec->kind;
    entry.scale = spec->scale;
    if (base == "armor_stand") {  // the small stand has a model of its own
        std::string smallError;
        if (auto small = loadEntityModel(dataDir, "minecraft:armor_stand_small#main", smallError)) entry.small = std::move(*small);
    }
    static const char* const kLayers[4] = {"#helmet", "#chestplate", "#leggings", "#boots"};
    for (std::size_t i = 0; i < 4; ++i) {  // HumanoidArmorLayer: the model's own armour layers, where the game has them
        std::string layerError;
        if (auto layer = loadEntityModel(dataDir, "minecraft:" + modelName + kLayers[i], layerError)) entry.armor[i] = std::move(*layer);
    }
    if (!baby && (type == "horse" || type == "donkey" || type == "mule" || type == "pig" || type == "strider" || type == "camel" || type == "camel_husk" || type.find("nautilus") != std::string::npos)) {
        std::string saddleError;
        if (auto saddle = loadEntityModel(dataDir, std::string("minecraft:") + (type == "zombie_nautilus_coral" ? "zombie_nautilus" : spec->model) + "#saddle", saddleError)) entry.saddle = std::move(*saddle);
    }
    if (base == "horse" || base.ends_with("llama")) {  // HorseArmorLayer / LlamaDecorLayer (a baby llama's decor on its own model)
        std::string bodyError;
        const char* layerModel = base == "horse" ? (baby ? nullptr : "minecraft:horse_armor#main") : baby ? "minecraft:llama_baby#decor" : "minecraft:llama#decor";
        if (layerModel != nullptr) {
            if (auto layer = loadEntityModel(dataDir, layerModel, bodyError)) entry.bodyLayer = std::move(*layer);
        }
    }
    if (!baby && (type.find("nautilus") != std::string::npos)) {  // the NAUTILUS_BODY equipment layer
        std::string bodyError;
        if (auto layer = loadEntityModel(dataDir, "minecraft:nautilus_armor#main", bodyError)) entry.bodyLayer = std::move(*layer);
    }
    if (type == "wolf") {  // WolfArmorLayer
        std::string bodyError;
        if (auto layer = loadEntityModel(dataDir, "minecraft:wolf_armor#main", bodyError)) entry.bodyLayer = std::move(*layer);
    }
    if (base == "happy_ghast") {  // HappyGhastHarnessLayer: the harness has a model of its own (the ghastling's too)
        std::string harnessError;
        if (auto harness = loadEntityModel(dataDir, baby ? "minecraft:happy_ghast_baby_harness#main" : "minecraft:happy_ghast_harness#main", harnessError)) entry.harness = std::move(*harness);
        if (auto ropes = loadEntityModel(dataDir, baby ? "minecraft:happy_ghast_baby_ropes#main" : "minecraft:happy_ghast_ropes#main", harnessError)) entry.ropes = std::move(*ropes);
    }
    if (base.starts_with("tropical_fish")) {  // TropicalFishPatternLayer: the pattern on a model of its own
        std::string patternError;
        if (auto pattern = loadEntityModel(dataDir, "minecraft:" + std::string(spec->model) + "#pattern", patternError)) entry.ropes = std::move(*pattern);
    }
    if (type == "breeze" || type == "creaking") {  // their eyes' own model, and the breeze's wind
        std::string layerError;
        if (auto eyes = loadEntityModel(dataDir, "minecraft:" + type + "#eyes", layerError)) entry.eyes = std::move(*eyes);
        if (type == "breeze") {
            if (auto wind = loadEntityModel(dataDir, "minecraft:breeze#wind", layerError)) entry.wind = std::move(*wind);
        }
    }
    if (type.starts_with("sulfur_cube")) {
        std::string outerError;
        if (auto outer = loadEntityModel(dataDir, "minecraft:" + type + "#main", outerError)) entry.outer = std::move(*outer);
        entry.outerTexture = type == "sulfur_cube" ? "sulfur_cube/sulfur_cube_outer" : "sulfur_cube/sulfur_cube_outer_small";
    }
    if (type == "slime") {  // SlimeOuterLayer: the see-through jelly round the core
        std::string outerError;
        if (auto outer = loadEntityModel(dataDir, "minecraft:slime#outer", outerError)) entry.outer = std::move(*outer);
    }
    // SkeletonClothingLayer, DrownedOuterLayer, FrostbiteOuterLayer (a frostbite's baby has none)
    static constexpr std::pair<std::string_view, const char*> kClothes[] = {
        {"stray", "skeleton/stray_overlay"}, {"bogged", "skeleton/bogged_overlay"}, {"drowned", "zombie/drowned_outer_layer"}, {"frostbite", "zombie/frostbite_outer_layer"}};
    for (const auto& [kind, picture] : kClothes) {
        if (base != kind || (baby && kind != "drowned")) continue;
        std::string clothesError;
        if (auto clothes = loadEntityModel(dataDir, "minecraft:" + modelName + "#outer", clothesError)) entry.clothes = std::move(*clothes), entry.clothesTexture = std::string(picture) + (baby ? "_baby" : "");
    }
    if (base == "sheep") {  // the fleece: a second model with its own (grey) picture, which is coloured by the sheep's dye (white here)
        std::string woolError;
        const auto woolBytes = resources.readBytes(ResourceLocation("minecraft", baby ? "textures/entity/sheep/sheep_wool_baby.png" : "textures/entity/sheep/sheep_wool.png"));
        auto woolImage = woolBytes ? decodePng(*woolBytes) : std::nullopt;
        if (auto wool = loadEntityModel(dataDir, baby ? "minecraft:sheep_baby#wool" : "minecraft:sheep#wool", woolError); wool && woolImage && !woolImage->empty()) {
            entry.wool = std::move(*wool);
            entry.woolPicture = std::move(*woolImage);
        }
    }
    entry.ok = true;
    return entry;
}

void dragonBodyChain(EntityPart& model, const std::array<float, 2>* hist, int age, float sub, float flap, int phase, double eggDist) {
    if (hist == nullptr) return;
    const float deg = kPi / 180.0f;
    const auto wrapD = [](float v) { return std::remainder(v, 360.0f); };
    const auto at = [&](int d) {  // where it was d ticks ago, lerped to now
        const std::array<float, 2>& newer = hist[(age - d) & 31];
        const std::array<float, 2>& older = hist[(age - d - 1) & 31];
        return std::array<float, 2>{older[0] + (newer[0] - older[0]) * sub, older[1] + (newer[1] - older[1]) * sub};
    };
    const bool sitting = phase == 4, landing = phase == 3 || phase == 5;
    const auto headOffset = [&](int part, const std::array<float, 2>& start, const std::array<float, 2>& point) {
        if (landing) return static_cast<float>(part) / static_cast<float>(std::max(eggDist / 4.0, 1.0));
        if (sitting) return static_cast<float>(part);
        if (part == 6) return 0.0f;
        return point[0] - start[0];
    };
    const std::array<float, 2> start = at(6);
    const float rot2y = wrapD(at(5)[1] - at(10)[1]);
    const float rot = wrapD(at(5)[1] + rot2y / 2.0f);
    float xx = 0.0f, yy = 20.0f, zz = -12.0f;
    for (int i = 0; i < 5; ++i) {  // the neck: each part turns with the curve and carries the next along
        const std::array<float, 2> point = at(5 - i);
        EntityPart* part = model.findDeep("neck" + std::to_string(i));
        if (part == nullptr) continue;
        part->rotation[1] = wrapD(point[1] - start[1]) * deg * 1.5f;
        part->rotation[0] = std::cos(static_cast<float>(i) * 0.45f + flap) * 0.15f + headOffset(i, start, point) * deg * 1.5f * 5.0f;
        part->rotation[2] = -wrapD(point[1] - rot) * deg * 1.5f;
        part->offset = {xx, yy, zz};
        xx -= std::sin(part->rotation[1]) * std::cos(part->rotation[0]) * 10.0f;
        yy += std::sin(part->rotation[0]) * 10.0f;
        zz -= std::cos(part->rotation[1]) * std::cos(part->rotation[0]) * 10.0f;
    }
    const std::array<float, 2> current = at(0);
    if (EntityPart* part = model.find("head")) {  // the head keeps the chain's last position and turns with the curve
        part->offset = {xx, yy, zz};
        part->rotation[1] = wrapD(current[1] - start[1]) * deg;
        part->rotation[0] = wrapD(headOffset(6, start, current)) * deg * 1.5f * 5.0f;
        part->rotation[2] = -wrapD(current[1] - rot) * deg;
    }
    if (EntityPart* part = model.find("body")) part->rotation[2] = -rot2y * 1.5f * deg;
    float tailX = 0.0f;
    xx = 0.0f, yy = 10.0f, zz = 60.0f;
    const std::array<float, 2> tailStart = at(11);
    for (int i = 0; i < 12; ++i) {  // the tail: the same curve behind it, swaying with the wingbeat
        const std::array<float, 2> point = at(12 + i);
        tailX += std::sin(static_cast<float>(i) * 0.45f + flap) * 0.05f;
        EntityPart* part = model.findDeep("tail" + std::to_string(i));
        if (part == nullptr) continue;
        part->rotation[1] = (wrapD(point[1] - tailStart[1]) * 1.5f + 180.0f) * deg;
        part->rotation[0] = tailX + (point[0] - tailStart[0]) * deg * 1.5f * 5.0f;
        part->rotation[2] = wrapD(point[1] - rot) * deg * 1.5f;
        part->offset = {xx, yy, zz};
        yy += std::sin(part->rotation[0]) * 10.0f;
        zz -= std::cos(part->rotation[1]) * std::cos(part->rotation[0]) * 10.0f;
        xx -= std::sin(part->rotation[1]) * std::cos(part->rotation[0]) * 10.0f;
    }
}

void MobRenderer::render(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& type, const MobPose& pose, BodyHands* hands) {
    // A baby with a model of its own is drawn with it, at its own size, and with the baby pictures: "<name>_baby", a villager's type
    // under baby/ (no profession or level layers on a baby); a layer with no baby picture is left off.
    const bool baby = pose.baby && load(type + "#baby").ok;
    if (pose.baby && loading_.pending(type + "#baby")) return;  // (not grown up meanwhile)
    Loaded& loaded = load(baby ? type + "#baby" : type);
    if (!loaded.ok) return;
    const auto babyPicture = [&](const std::string& name) -> std::string {
        if (!baby || name.empty()) return name;
        if (name.starts_with("panda/panda_")) return "panda/" + name.substr(12) + "_panda_baby";  // (the cubs' pictures: aggressive_panda_baby and so on)
        for (const char* family : {"villager/", "zombie_villager/"}) {
            const std::string typeDir = std::string(family) + "type/";
            if (name.starts_with(typeDir)) return std::string(family) + "baby/" + name.substr(typeDir.size());
            if (name.starts_with(family) && name.find('/', std::string_view(family).size()) != std::string::npos) return {};  // (profession, level)
        }
        return name + "_baby";
    };
    EntityPart& model = loaded.posed;  // posed on a copy
    model = loaded.kind == 'S' && (pose.standFlags & 1) != 0 && loaded.small ? *loaded.small : loaded.model;
    if (loaded.kind == 'S') {  // ArmorStandModel.setupAnim: every part turned as the pose says; the sticks follow the body; arms and the base plate only when the flags say so
        const auto turn = [&](const char* name, const std::array<float, 3>& degrees) {
            if (EntityPart* part = model.find(name)) part->rotation = {degrees[0] * kDegrees, degrees[1] * kDegrees, degrees[2] * kDegrees};
        };
        turn("head", pose.standPose[0]);
        turn("body", pose.standPose[1]);
        turn("left_arm", pose.standPose[2]);
        turn("right_arm", pose.standPose[3]);
        turn("left_leg", pose.standPose[4]);
        turn("right_leg", pose.standPose[5]);
        for (const char* stick : {"right_body_stick", "left_body_stick", "shoulder_stick"}) turn(stick, pose.standPose[1]);
        const bool arms = (pose.standFlags & 4) != 0, plate = (pose.standFlags & 8) == 0;
        model.children.erase(std::remove_if(model.children.begin(), model.children.end(), [&](const EntityPart& c) { return !plate && c.name == "base_plate"; }),
                             model.children.end());
        for (const char* arm : {"left_arm", "right_arm"}) {  // (not seen, but there: what it holds and wears still hangs from the model)
            if (EntityPart* part = arms ? nullptr : model.find(arm)) part->polygons.clear(), part->children.clear();
        }
    }
    if (!pose.chested && (type == "donkey" || type == "mule" || type.ends_with("llama"))) dropChests(model);
    const float p = pose.walkPosition * 0.6662f, s = pose.walkSpeed;
    if (loaded.kind == 'a' || loaded.kind == 'b' || loaded.kind == 'q' || loaded.kind == 's') {
        if (EntityPart* head = model.find("head")) {
            head->rotation[1] = pose.headYaw * kDegrees;
            head->rotation[0] = pose.headPitch * kDegrees;
        }
    }
    if (loaded.kind == 'D') {  // EnderDragonModel.setupAnim: the wings beat about once a second and a half. The wings hang under body,
        // their tips under the wings and the jaw under head (the game's model), so these are looked for deep, not among the root's children.
        const float f = static_cast<float>(pose.ageTicks) * 0.075f * 2.0f * kPi * 0.5f / 1.0f;
        const float xr = 0.125f - std::cos(f) * 0.2f, wing = -(std::sin(f) + 0.125f) * 0.8f, tip = (std::sin(f + 2.0f) + 0.5f) * 0.75f;
        if (EntityPart* part = model.findDeep("left_wing")) part->rotation = {xr, -0.25f, wing};
        if (EntityPart* part = model.findDeep("left_wing_tip")) part->rotation[2] = tip;
        if (EntityPart* part = model.findDeep("right_wing")) part->rotation = {xr, 0.25f, -wing};
        if (EntityPart* part = model.findDeep("right_wing_tip")) part->rotation[2] = -tip;
        if (EntityPart* part = model.findDeep("jaw")) part->rotation[0] = (std::sin(f) + 1.0f) * 0.2f;
        {  // EnderDragonModel's legs: they swing back and forth a little with the wingbeat (EnderDragonModel.setupAnim)
            const float b0 = std::sin(f - 1.0f) + 1.0f, bounce = (b0 * b0 + b0 * 2.0f) * 0.05f;
            const float legs[6][2] = {{1.0f, 0.1f}, {0.5f, 0.1f}, {0.75f, 0.1f}, {1.3f, 0.1f}, {-0.5f, -0.1f}, {0.75f, 0.1f}};
            const char* const names[6] = {"_hind_leg", "_hind_leg_tip", "_hind_foot", "_front_leg", "_front_leg_tip", "_front_foot"};
            for (const char* side : {"left", "right"})
                for (int i = 0; i < 6; ++i)
                    if (EntityPart* part = model.findDeep(std::string(side) + names[i])) part->rotation[0] = legs[i][0] + bounce * legs[i][1];
        }
        // the neck and the tail bend after the flight curve, from where the dragon has been
        dragonBodyChain(model, pose.dragonHist, pose.dragonAge, static_cast<float>(pose.ageTicks - std::floor(pose.ageTicks)), f,
                        pose.dragonPhase, pose.dragonEggDist);
    }
    if (loaded.kind == 'C') {  // EndCrystalRenderer: the glass cubes turn and bob over the base
        const float t = static_cast<float>(pose.ageTicks);
        if (EntityPart* part = model.find("outer_glass")) {
            part->rotation[1] = t * 3.0f * kDegrees;
            part->offset[1] = 24.0f + std::sin(t * 0.2f) * 2.0f;
        }
        if (EntityPart* part = model.find("inner_glass")) part->rotation = {0.6f * std::sin(t * 0.1f), t * 3.0f * kDegrees, 0.6f * std::cos(t * 0.1f)};
        if (EntityPart* part = model.find("cube")) part->rotation = {0.6f * std::cos(t * 0.1f), t * 3.0f * kDegrees, 0.6f * std::sin(t * 0.1f)};
    }
    const float swingA = pose.sitting ? 0.0f : std::cos(p) * 1.4f * s, swingB = pose.sitting ? 0.0f : std::cos(p + kPi) * 1.4f * s;
    if (loaded.kind == 'q') {  // QuadrupedModel.setupAnim: the legs on a diagonal go together
        if (EntityPart* leg = model.find("right_hind_leg")) leg->rotation[0] = swingA;
        if (EntityPart* leg = model.find("left_hind_leg")) leg->rotation[0] = swingB;
        if (EntityPart* leg = model.find("right_front_leg")) leg->rotation[0] = swingB;
        if (EntityPart* leg = model.find("left_front_leg")) leg->rotation[0] = swingA;
    } else if (loaded.kind == 'a' || loaded.kind == 'b') {  // HumanoidModel.setupAnim
        if (EntityPart* leg = model.find("right_leg")) leg->rotation[0] = swingA;
        if (EntityPart* leg = model.find("left_leg")) leg->rotation[0] = swingB;
        if (pose.riding) {  // (riding: the legs out in front and apart)
            if (EntityPart* leg = model.find("right_leg")) leg->rotation = {-1.4137167f, 0.31415927f, 0.07853982f};
            if (EntityPart* leg = model.find("left_leg")) leg->rotation = {-1.4137167f, -0.31415927f, -0.07853982f};
        }
        EntityPart* rightArm = model.find("right_arm");
        EntityPart* leftArm = model.find("left_arm");
        const float age = static_cast<float>(pose.ageTicks);
        if (loaded.kind == 'a') {  // AnimationUtils.animateZombieArms: out in front, with the little drift of the arms
            if (rightArm != nullptr) {
                rightArm->rotation[0] = -kPi / 2.0f + std::sin(age * 0.067f) * 0.05f;
                rightArm->rotation[1] = -0.1f;
                rightArm->rotation[2] = std::cos(age * 0.09f) * 0.05f + 0.05f;
            }
            if (leftArm != nullptr) {
                leftArm->rotation[0] = -kPi / 2.0f - std::sin(age * 0.067f) * 0.05f;
                leftArm->rotation[1] = 0.1f;
                leftArm->rotation[2] = -(std::cos(age * 0.09f) * 0.05f + 0.05f);
            }
            if (pose.swing > 0.0f) {  // (at a blow both come down and together)
                const float in = std::sin(pose.swing * kPi), down = std::sin((1.0f - (1.0f - pose.swing) * (1.0f - pose.swing)) * kPi);
                if (rightArm != nullptr) rightArm->rotation[0] += in * 1.2f - down * 0.4f, rightArm->rotation[1] += in * 0.6f;
                if (leftArm != nullptr) leftArm->rotation[0] += in * 1.2f - down * 0.4f, leftArm->rotation[1] -= in * 0.6f;
            }
        } else {
            if (rightArm != nullptr) rightArm->rotation[0] = std::cos(p + kPi) * 2.0f * s * 0.5f;
            if (leftArm != nullptr) leftArm->rotation[0] = std::cos(p) * 2.0f * s * 0.5f;
            if (pose.swing > 0.0f && rightArm != nullptr) {  // HumanoidModel.setupAttackAnimation (ponytail: the arm alone, the body does not turn with it)
                const float left = 1.0f - pose.swing, down = std::sin((1.0f - left * left * left * left) * kPi), in = std::sin(pose.swing * kPi);
                rightArm->rotation[0] -= down * 1.2f - in * (pose.headPitch * kDegrees - 0.7f) * 0.75f;
                rightArm->rotation[1] += std::sin(std::sqrt(pose.swing) * 2.0f * kPi) * 0.4f;
                rightArm->rotation[2] -= in * 0.4f;
            }
        }
        if (pose.aim != MobPose::Aim::None && rightArm != nullptr && leftArm != nullptr) {
            const EntityPart* head = model.find("head");
            const float headX = head != nullptr ? head->rotation[0] : 0.0f, headY = head != nullptr ? head->rotation[1] : 0.0f;
            switch (pose.aim) {
                case MobPose::Aim::None: break;
                case MobPose::Aim::Bow:
                    if (type == "illusioner") {  // IllagerModel.setupAnim, BOW_AND_ARROW
                        rightArm->rotation = {-kPi / 2.0f + headX, -0.1f + headY, 0.0f};
                        leftArm->rotation = {-0.9424779f + headX, headY - 0.4f, kPi / 2.0f};
                    } else {  // HumanoidModel.poseRightArm, BOW_AND_ARROW: both arms up along the look, the string hand a little in
                        rightArm->rotation = {-kPi / 2.0f + headX, -0.1f + headY, 0.0f};
                        leftArm->rotation = {-kPi / 2.0f + headX, 0.5f + headY, 0.0f};
                    }
                    break;
                case MobPose::Aim::CrossbowHold:  // AnimationUtils.animateCrossbowHold
                    rightArm->rotation = {-kPi / 2.0f + headX + 0.1f, -0.3f + headY, 0.0f};
                    leftArm->rotation = {-1.5f + headX, 0.6f + headY, 0.0f};
                    break;
                case MobPose::Aim::CrossbowCharge: {  // AnimationUtils.animateCrossbowCharge
                    const float drawn = std::clamp(pose.crossbowTicks / 25.0f, 0.0f, 1.0f);
                    rightArm->rotation = {-0.97079635f, -0.8f, 0.0f};
                    leftArm->rotation = {-0.97079635f + (-kPi / 2.0f + 0.97079635f) * drawn, 0.4f + 0.45f * drawn, 0.0f};
                    break;
                }
                case MobPose::Aim::Blade: {  // SkeletonModel.setupAnim, after someone without a bow: both arms out in front, down and together at a blow
                    const float in = std::sin(pose.swing * kPi), down = std::sin((1.0f - (1.0f - pose.swing) * (1.0f - pose.swing)) * kPi);
                    rightArm->rotation = {-kPi / 2.0f - in * 1.2f + down * 0.4f, -(0.1f - in * 0.6f), 0.0f};
                    leftArm->rotation = {-kPi / 2.0f - in * 1.2f + down * 0.4f, 0.1f - in * 0.6f, 0.0f};
                    break;
                }
            }
            if (pose.aim == MobPose::Aim::Bow || pose.aim == MobPose::Aim::Blade) {  // AnimationUtils.bobArms
                const float roll = std::cos(age * 0.09f) * 0.05f + 0.05f, lift = std::sin(age * 0.067f) * 0.05f;
                rightArm->rotation[2] += roll, leftArm->rotation[2] -= roll;
                rightArm->rotation[0] += lift, leftArm->rotation[0] -= lift;
            }
        }
        if (pose.casting) {  // IllagerModel.setupAnim, SPELLCASTING: both arms raised to the sides, waving
            for (EntityPart* arm : {rightArm, leftArm}) {
                if (arm == nullptr) continue;
                const float side = arm == rightArm ? 1.0f : -1.0f;
                arm->offset[0] = -5.0f * side;
                arm->offset[2] = 0.0f;
                arm->rotation = {std::cos(age * 0.6662f) * 0.25f, 0.0f, 2.3561945f * side};
            }
        }
    }
    if (type == "guardian" || type == "elder_guardian") {  // GuardianModel.setupAnim: spikes in and out (with a shiver), the tail, the eye
        static constexpr float kX[12] = {0, 0, 8, -8, -8, 8, 8, -8, 0, 0, 8, -8}, kY[12] = {-8, -8, -8, -8, 0, 0, 0, 0, 8, 8, 8, 8}, kZ[12] = {8, -8, 0, 0, -8, -8, 8, 8, 8, -8, 0, 0};
        const float in = (1.0f - pose.spikes) * 0.55f;
        for (int i = 0; i < 12; ++i) {
            if (EntityPart* spike = model.find("spike" + std::to_string(i))) {
                const float k = 1.0f + std::cos(static_cast<float>(pose.ageTicks) * 1.5f + static_cast<float>(i)) * 0.01f - in;
                spike->offset = {kX[i] * k, 16.0f + kY[i] * k, kZ[i] * k};
            }
        }
        const float wave = std::sin(pose.tail);
        if (EntityPart* t = model.find("tail0")) t->rotation[1] = wave * kPi * 0.05f;
        if (EntityPart* t = model.find("tail1")) t->rotation[1] = wave * kPi * 0.1f;
        if (EntityPart* t = model.find("tail2")) t->rotation[1] = wave * kPi * 0.15f;
        if (EntityPart* eye = model.find("eye")) eye->offset = {pose.eyeX, pose.eyeY, -8.25f};
    }
    if (type == "parrot") {  // ParrotModel.prepare and setupAnim, by its pose: flying legs tucked back, sitting low with legs folded, dancing
        EntityPart* head = model.find("head");
        EntityPart* body = model.find("body");
        EntityPart* tail = model.find("tail");
        EntityPart* lw = model.find("left_wing");
        EntityPart* rw = model.find("right_wing");
        EntityPart* ll = model.find("left_leg");
        EntityPart* rl = model.find("right_leg");
        if (head != nullptr && body != nullptr && tail != nullptr && lw != nullptr && rw != nullptr && ll != nullptr && rl != nullptr) {
            const int ps = pose.parrotPose;
            const float age = static_cast<float>(pose.ageTicks), flap = pose.flap;
            if (ps == 0) ll->rotation[0] += 0.6981317f, rl->rotation[0] += 0.6981317f;
            if (ps == 2) {
                for (EntityPart* q : {head, tail, body, lw, rw, ll, rl}) q->offset[1] += 1.9f;
                tail->rotation[0] += 0.5235988f;
                lw->rotation[2] = -0.0873f, rw->rotation[2] = 0.0873f;
                ll->rotation[0] += kPi / 2.0f, rl->rotation[0] += kPi / 2.0f;
            }
            if (ps == 3) {
                ll->rotation[2] = -0.34906584f, rl->rotation[2] = 0.34906584f;
                const float c = std::cos(age), sn = std::sin(age);
                for (EntityPart* q : {head, body, lw, rw, tail}) q->offset[0] += c, q->offset[1] += sn;
                head->rotation = {0.0f, 0.0f, std::sin(age) * 0.4f};
                lw->rotation[2] = -0.0873f - flap, rw->rotation[2] = 0.0873f + flap;
            } else if (ps != 2) {
                if (ps == 1) {
                    ll->rotation[0] += std::cos(pose.walkPosition * 0.6662f) * 1.4f * pose.walkSpeed;
                    rl->rotation[0] += std::cos(pose.walkPosition * 0.6662f + kPi) * 1.4f * pose.walkSpeed;
                }
                const float f = flap * 0.3f;
                tail->rotation[0] += std::cos(pose.walkPosition * 0.6662f) * 0.3f * pose.walkSpeed;
                for (EntityPart* q : {head, tail, body, lw, rw, ll, rl}) q->offset[1] += f;
                lw->rotation[2] = -0.0873f - flap, rw->rotation[2] = 0.0873f + flap;
            }
        }
    }
    if (type == "shulker") {  // ShulkerModel.setupAnim: the lid rises with the peek, turning a little, and shivers when wide open
        const float a = (0.5f + pose.peek) * kPi;
        const float f2 = -1.0f + std::sin(a);
        const float f3 = a > kPi ? std::sin(static_cast<float>(pose.ageTicks) * 0.1f) * 0.7f : 0.0f;
        if (EntityPart* lid = model.find("lid")) {
            lid->offset[1] = 16.0f + std::sin(a) * 8.0f + f3;
            lid->rotation[1] = pose.peek > 0.3f ? f2 * f2 * f2 * f2 * kPi * 0.125f : 0.0f;
        }
    }
    if (type == "iron_golem") {  // IronGolemModel.setupAnim: legs and arms on a triangle wave of the walk; through a blow both arms swing up and down
        const auto wave = [](float x, float period) { return (std::abs(std::fmod(x, period) - period * 0.5f) - period * 0.25f) / (period * 0.25f); };
        const float w = wave(pose.walkPosition, 13.0f);
        if (EntityPart* leg = model.find("right_leg")) leg->rotation[0] = -1.5f * w * s;
        if (EntityPart* leg = model.find("left_leg")) leg->rotation[0] = 1.5f * w * s;
        const float swing = -2.0f + 1.5f * wave(pose.attack, 10.0f);
        const bool offer = pose.attack <= 0.0f && pose.offerFlower > 0;  // (the poppy held out: the right arm up a little, the left still)
        if (EntityPart* arm = model.find("right_arm")) arm->rotation[0] = pose.attack > 0.0f ? swing : offer ? -0.8f + 0.025f * wave(static_cast<float>(pose.offerFlower), 70.0f) : (-0.2f + 1.5f * w) * s;
        if (EntityPart* arm = model.find("left_arm")) arm->rotation[0] = pose.attack > 0.0f ? swing : offer ? 0.0f : (-0.2f - 1.5f * w) * s;
    }
    poseMob(model, type, baby, pose);
    if (pose.sitting && type == "wolf") {  // WolfModel.setupAnim, sitting
        const auto place = [&](const char* name, float x, float y, float z, float xRot) {
            if (EntityPart* part = model.find(name)) {
                part->offset = {x, y, z};
                part->rotation[0] = xRot;
            }
        };
        place("upper_body", -1.0f, 16.0f, -3.0f, 1.2566371f);
        place("body", 0.0f, 18.0f, 0.0f, 0.7853982f);
        if (EntityPart* tail = model.find("tail")) tail->offset = {-1.0f, 21.0f, 6.0f};
        place("right_hind_leg", -2.5f, 22.7f, 2.0f, 4.712389f);
        place("left_hind_leg", 0.5f, 22.7f, 2.0f, 4.712389f);
        place("right_front_leg", -2.49f, 17.0f, -4.0f, 5.811947f);
        place("left_front_leg", 0.51f, 17.0f, -4.0f, 5.811947f);
    } else if (pose.sitting && type == "cat") {  // FelineModel.prepareMobModel, sitting
        const auto move = [&](const char* name, float dy, float dz) {
            if (EntityPart* part = model.find(name)) {
                part->offset[1] += dy;
                part->offset[2] += dz;
            }
        };
        if (EntityPart* body = model.find("body")) body->rotation[0] = kPi / 4.0f;
        move("body", -4.0f, 5.0f);
        move("head", -3.3f, 1.0f);
        move("tail1", 8.0f, -2.0f);
        move("tail2", 2.0f, -0.8f);
        if (EntityPart* t = model.find("tail1")) t->rotation[0] = 1.7278761f;
        if (EntityPart* t = model.find("tail2")) t->rotation[0] = 2.670354f;
        for (const char* leg : {"left_front_leg", "right_front_leg"}) {
            if (EntityPart* part = model.find(leg)) {
                part->rotation[0] = -0.15707964f;
                part->offset[1] = 16.1f;
                part->offset[2] = -7.0f;
            }
        }
        for (const char* leg : {"left_hind_leg", "right_hind_leg"}) {
            if (EntityPart* part = model.find(leg)) {
                part->rotation[0] = -kPi / 2.0f;
                part->offset[1] = 21.0f;
                part->offset[2] = 1.0f;
            }
        }
    }
    if (type == "cat" && (pose.lie > 0.0f || pose.lieTail > 0.0f || pose.relax > 0.0f)) {  // AbstractFelineModel.setupAnim: on its side, its paws out
        const auto to = [](float& v, float goal, float k) { v += (goal - v) * k; };
        const auto turn = [&](const char* name, int axis, float goal, float k) {
            if (EntityPart* part = model.find(name)) to(part->rotation[static_cast<std::size_t>(axis)], goal, k);
        };
        if (pose.lie > 0.0f) {
            turn("head", 2, -1.2707963f, pose.lie), turn("head", 1, 1.2707963f, pose.lie);
            turn("left_front_leg", 0, -1.2707963f, 1.0f), turn("right_front_leg", 0, -0.47079635f, 1.0f), turn("right_front_leg", 2, -0.2f, 1.0f);
            turn("left_hind_leg", 0, -0.4f, 1.0f), turn("right_hind_leg", 0, 0.5f, 1.0f), turn("right_hind_leg", 2, -0.5f, 1.0f);
            if (EntityPart* part = model.find("right_front_leg")) part->offset[0] += 1.0f;
            if (EntityPart* part = model.find("right_hind_leg")) part->offset[0] += 0.8f, part->offset[1] += 2.0f;
        }
        turn("tail1", 0, 0.8f, pose.lieTail), turn("tail2", 0, -0.4f, pose.lieTail);
        turn("head", 0, -0.58177644f, pose.relax);
    }
    // The poses the game gives these animals (ArmadilloModel, SnifferModel, GoatModel, FoxModel / AdultFoxModel, PandaModel).
    const std::function<EntityPart*(EntityPart&, const char*)> deep = [&](EntityPart& at, const char* name) -> EntityPart* {
        if (EntityPart* c = at.find(name)) return c;
        for (EntityPart& c : at.children) {
            if (EntityPart* f = deep(c, name)) return f;
        }
        return nullptr;
    };
    const auto hide = [&](const char* name) {
        if (EntityPart* part = deep(model, name)) part->polygons.clear(), part->children.clear();
    };
    const float age = static_cast<float>(pose.ageTicks);
    if (type == "armadillo" || type == "sniffer") {  // (the head sits in the body: turned here; the armadillo's within -22.5..25 and -32.5..32.5)
        if (EntityPart* head = deep(model, "head")) {
            const bool a = type == "armadillo";
            head->rotation[0] = (a ? std::clamp(pose.headPitch, -22.5f, 25.0f) : pose.headPitch) * kDegrees;
            head->rotation[1] = (a ? std::clamp(pose.headYaw, -32.5f, 32.5f) : pose.headYaw) * kDegrees;
        }
    }
    if (type == "armadillo") {
        if (pose.inShell) {
            if (EntityPart* body = model.find("body")) body->polygons.clear();
            hide("left_hind_leg");
            hide("right_hind_leg");
            hide("tail");
        } else {
            hide("cube");
        }
    }
    if (type == "goat") {
        if ((pose.horns & 1) == 0) hide("left_horn");
        if ((pose.horns & 2) == 0) hide("right_horn");
    }
    if (type == "fox") {
        EntityPart* body = model.find("body");
        EntityPart* head = model.find("head");
        if (pose.crouch > 0.0f && body != nullptr && head != nullptr) {  // setCrouchingPose: lower, tilted, swaying
            const float f = std::cos(age) * 0.05f;
            body->offset[1] += pose.crouch;
            body->rotation[0] += 0.10471976f;
            body->rotation[1] = f;
            head->offset[1] += pose.crouch * (baby ? 0.5f : 1.0f);
            head->rotation = {0.0f, 0.0f, 0.0f};
            for (const char* leg : {"right_hind_leg", "left_hind_leg"}) {
                if (EntityPart* l = model.find(leg)) l->rotation[2] = f;
            }
            for (const char* leg : {"right_front_leg", "left_front_leg"}) {
                if (EntityPart* l = model.find(leg)) l->rotation[2] = f / 2.0f;
            }
        } else if (pose.foxSleeping && body != nullptr && head != nullptr) {  // setSleepingPose: curled on its side, the legs tucked away
            body->rotation[2] = -1.5707964f;
            body->offset[1] += 5.0f;
            if (EntityPart* tail = deep(model, "tail")) tail->rotation[0] = -2.6179938f;
            head->offset[0] += 2.0f;
            head->offset[1] += 2.99f;
            head->rotation = {0.0f, -2.0943952f, std::cos(age * 0.027f) / 22.0f};
            for (const char* leg : {"right_hind_leg", "left_hind_leg", "right_front_leg", "left_front_leg"}) hide(leg);
        }
        if (pose.pouncing && body != nullptr && head != nullptr) {  // setPouncingPose
            body->offset[1] -= pose.crouch / 2.0f;
            head->offset[1] -= pose.crouch / 2.0f;
        }
    }
    if (type == "panda") {  // PandaModel.setupAnim
        EntityPart* head = model.find("head");
        EntityPart* body = model.find("body");
        EntityPart* rh = model.find("right_hind_leg");
        EntityPart* lh = model.find("left_hind_leg");
        EntityPart* rf = model.find("right_front_leg");
        EntityPart* lf = model.find("left_front_leg");
        const auto lerpRad = [](float a, float from, float to) { return from + a * std::remainder(to - from, 2.0f * kPi); };
        if (head != nullptr && body != nullptr && rh != nullptr && lh != nullptr && rf != nullptr && lf != nullptr) {
            if (pose.unhappy) {
                head->rotation[1] = 0.35f * std::sin(0.6f * age);
                head->rotation[2] = 0.35f * std::sin(0.6f * age);
                rf->rotation[0] = -0.75f * std::sin(0.3f * age);
                lf->rotation[0] = 0.75f * std::sin(0.3f * age);
            } else {
                head->rotation[2] = 0.0f;
            }
            if (pose.sneeze > 0) {
                if (pose.sneeze < 15) head->rotation[0] = -0.7853982f * static_cast<float>(pose.sneeze) / 14.0f;
                else if (pose.sneeze < 20) head->rotation[0] = -0.7853982f + 0.7853982f * (static_cast<float>(pose.sneeze) - 15.0f) / 5.0f;
            }
            if (pose.sit > 0.0f) {  // animateSitting
                body->rotation[0] = lerpRad(pose.sit, body->rotation[0], 1.7407963f);
                head->rotation[0] = lerpRad(pose.sit, head->rotation[0], 1.5707964f);
                rf->rotation[2] = -0.27079642f;
                lf->rotation[2] = 0.27079642f;
                rh->rotation[2] = 0.5707964f;
                lh->rotation[2] = -0.5707964f;
                if (pose.eating) {
                    head->rotation[0] = 1.5707964f + 0.2f * std::sin(age * 0.6f);
                    rf->rotation[0] = -0.4f - 0.2f * std::sin(age * 0.6f);
                    lf->rotation[0] = -0.4f - 0.2f * std::sin(age * 0.6f);
                }
                if (pose.scared) {
                    head->rotation[0] = 2.1707964f;
                    rf->rotation[0] = -0.9f;
                    lf->rotation[0] = -0.9f;
                }
            } else {
                rh->rotation[2] = lh->rotation[2] = rf->rotation[2] = lf->rotation[2] = 0.0f;
            }
            if (pose.lieOnBack > 0.0f) {
                rh->rotation[0] = -0.6f * std::sin(age * 0.15f);
                lh->rotation[0] = 0.6f * std::sin(age * 0.15f);
                rf->rotation[0] = 0.3f * std::sin(age * 0.25f);
                lf->rotation[0] = -0.3f * std::sin(age * 0.25f);
                head->rotation[0] = lerpRad(pose.lieOnBack, head->rotation[0], 1.5707964f);
            }
            if (pose.roll > 0.0f) {
                head->rotation[0] = lerpRad(1.0f, head->rotation[0], 2.0561945f);
                rh->rotation[0] = -0.5f * std::sin(age * 0.5f);
                lh->rotation[0] = 0.5f * std::sin(age * 0.5f);
                rf->rotation[0] = 0.5f * std::sin(age * 0.5f);
                lf->rotation[0] = -0.5f * std::sin(age * 0.5f);
            }
        }
    }
    if (pose.walkAnimation != nullptr && pose.walkScale > 0.0f) applyKeyframes(model, *pose.walkAnimation, pose.walkSeconds, pose.walkScale);
    const double k = static_cast<double>(loaded.scale) * (baby ? 1.0 : static_cast<double>(pose.sizeScale));
    Xf entity;
    if (loaded.kind == 'B') {  // BoatRenderer: up by 0.375, turned about Y, the model's y-down mirrored space flipped, and a quarter turn
        entity = mul(scaling({-1.0, -1.0, 1.0}), rotY(90.0 * static_cast<double>(kDegrees)));
        entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
        entity = mul(translation({0.0, 0.375, 0.0}), entity);
    } else if (loaded.kind == 'H') {  // CushionRenderer: turned to the nearest quarter, the y-down model flipped onto its place
        const double quarter = std::floor(static_cast<double>(pose.bodyYaw) / 90.0 + 0.5) * 90.0;
        entity = mul(rotY((180.0 - quarter) * static_cast<double>(kDegrees)), mul(rotX(static_cast<double>(kPi)), translation({0.0, -0.25, 0.0})));
    } else if (loaded.kind == 'M') {  // AbstractMinecartRenderer: up by 0.375, turned about Y along the rail, tilted on a slope, the model's mirrored space flipped
        entity = mul(rotZ(-static_cast<double>(pose.headPitch) * static_cast<double>(kDegrees)), scaling({-1.0, -1.0, 1.0}));
        entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
        entity = mul(translation({0.0, 0.375, 0.0}), entity);
    } else if (loaded.kind == 'T') {  // ThrownTridentRenderer: as an arrow, and a quarter turn more about Z
        entity = mul(rotY((static_cast<double>(pose.bodyYaw) - 90.0) * static_cast<double>(kDegrees)), rotZ((static_cast<double>(pose.headPitch) + 90.0) * static_cast<double>(kDegrees)));
    } else if (loaded.kind == 'F') {  // EvokerFangsRenderer / EvokerFangsModel: hidden until they snap; up out of the ground and the jaws close
        if (pose.fangs <= 0.0f) return;
        const float t = pose.fangs;
        float f = std::min(t * 2.0f, 1.0f);
        f = 1.0f - f * f * f;
        const float rise = (t + std::sin(t * 2.7f)) * 0.6f * 12.0f;
        if (EntityPart* base = model.find("base")) base->offset[1] = 24.0f - rise;
        if (EntityPart* jaw = model.find("upper_jaw")) jaw->rotation[2] = kPi - f * 0.35f * kPi;
        if (EntityPart* jaw = model.find("lower_jaw")) jaw->rotation[2] = kPi + f * 0.35f * kPi;
        const double grow = t > 0.9f ? 2.0 * (1.0 - static_cast<double>(t)) / 0.1 : 2.0;
        entity = mul(scaling({-grow * 0.5, -grow * 0.5, grow * 0.5}), translation({0.0, -1.501, 0.0}));
        entity = mul(rotY((90.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
    } else if (loaded.kind == 'K') {  // WitherSkullRenderer: the skull turned to its flight, the model's y-down space flipped
        entity = mul(rotX(-static_cast<double>(pose.headPitch) * static_cast<double>(kDegrees)), scaling({-1.0, -1.0, 1.0}));
        entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
    } else if (loaded.kind == 'A') {  // ArrowRenderer: turned about Y (the yaw less a quarter turn) and tilted about Z (the pitch, up being positive): its length is along its flight
        entity = mul(rotY((static_cast<double>(pose.bodyYaw) - 90.0) * static_cast<double>(kDegrees)), rotZ(static_cast<double>(pose.headPitch) * static_cast<double>(kDegrees)));
    } else if (loaded.kind == 'C') {  // EndCrystalRenderer: scaled by 2 and down by half (not a living entity: no flip, the base below, the glass above)
        entity = mul(scaling({2.0, 2.0, 2.0}), translation({0.0, -0.5, 0.0}));
    } else {  // LivingEntityRenderer: turned about Y, the model's y-down mirrored space flipped, dropped by 1.501 (and the size of the type)
        double sx = 1.0, sy = 1.0;
        if (pose.swell > 0.0f) {  // CreeperRenderer.scale: it swells and shivers
            const float g = std::clamp(pose.swell, 0.0f, 1.0f);
            const double shiver = 1.0 + static_cast<double>(std::sin(g * 100.0f) * g * 0.01f);
            const double f = static_cast<double>(g * g * g * g);
            sx = (1.0 + f * 0.4) * shiver;
            sy = (1.0 + f * 0.1) / shiver;
        }
        const MobMotion* motion = pose.motion;
        const float partial = pose.partial;
        if (motion != nullptr && pose.sizeScale > 0.0f && (type == "slime" || type == "magma_cube" || type.starts_with("sulfur_cube"))) {  // AbstractCubeMobRenderer.applySizeAndSquish
            const double wide = 1.0 / (static_cast<double>(motion->squishO + (motion->squish - motion->squishO) * partial) / (static_cast<double>(pose.sizeScale) * 0.5 + 1.0) + 1.0);
            sx *= wide;
            sy /= wide;
        }
        const double drop = type == "sulfur_cube" ? -0.5835 : type == "sulfur_cube_small" ? -0.3235 : -1.501;  // (SulfurCubeRenderer.scale: its model is made round its middle)
        entity = mul(scaling({-k * sx, -k * sy, k * sx}), translation({0.0, drop, 0.0}));
        const auto turned = [](double degrees) { return degrees * static_cast<double>(kDegrees); };
        if (pose.lean != 0.0f) entity = mul(rotX(turned(static_cast<double>(pose.lean))), entity);
        if (motion != nullptr && (type == "squid" || type == "glow_squid")) {  // SquidRenderer.setupRotations: along its way, turning about it
            entity = mul(translation({0.0, baby ? -0.6 : -1.2, 0.0}), entity);
            entity = mul(rotY(turned(static_cast<double>(motion->spinO + (motion->spin - motion->spinO) * partial))), entity);
            entity = mul(rotX(turned(static_cast<double>(motion->tiltO + (motion->tilt - motion->tiltO) * partial))), entity);
            entity = mul(translation({0.0, baby ? 0.25 : 0.5, 0.0}), entity);
        }
        if (type == "phantom") entity = mul(rotX(turned(static_cast<double>(pose.headPitch))), entity);  // (PhantomRenderer; up is positive, the game's too)
        if (type == "cod" || type == "salmon" || type.starts_with("tropical_fish")) {  // CodRenderer and its kin: it wriggles, and lies on its side out of the water
            const bool salmon = type == "salmon";
            if (!pose.inWater) entity = mul(translation({type == "cod" ? 0.1 : 0.2, 0.1, type == "cod" ? -0.1 : 0.0}), mul(rotZ(turned(90.0)), entity));
            entity = mul(rotY(turned((salmon && !pose.inWater ? 5.59 : 4.3) * std::sin((salmon && !pose.inWater ? 1.02 : 0.6) * pose.ageTicks))), entity);
        }
        if (type.starts_with("pufferfish")) entity = mul(translation({0.0, std::cos(pose.ageTicks * 0.05) * 0.08, 0.0}), entity);
        if (pose.upsideDown > 0.0f) entity = mul(translation({0.0, static_cast<double>(pose.upsideDown) + 0.1, 0.0}), mul(rotZ(static_cast<double>(kPi)), entity));  // (LivingEntityRenderer.isEntityUpsideDown)
        if (type == "cat" && pose.lie > 0.0f) {  // CatRenderer.setupRotations: over onto its side, up against whoever sleeps there
            const double f = static_cast<double>(pose.lie);
            entity = mul(translation({0.15 * f, 0.0, 0.0}), entity);
            entity = mul(translation({0.4 * f, 0.15 * f, 0.1 * f}), mul(rotZ(f * 90.0 * static_cast<double>(kDegrees)), entity));
        }
        if (type == "panda") {  // PandaRenderer.setupRotations: sitting it rocks back onto its rump, lying it turns onto its back, rolling it tumbles over
            if (pose.sit > 0.0f) {
                const double f = static_cast<double>(pose.sit);
                if (pose.scared && baby) entity = mul(translation({0.0, 0.8, 0.55}), entity);  // (a cowering cub)
                entity = mul(translation({0.0, -f, 0.0}), entity);
                entity = mul(rotX(f * 90.0 * static_cast<double>(kDegrees)), entity);
                entity = mul(translation({0.0, 0.8 * f, 0.0}), entity);
            }
            if (pose.lieOnBack > 0.0f) {
                const double f = static_cast<double>(pose.lieOnBack);
                entity = mul(rotX(f * 180.0 * static_cast<double>(kDegrees)), entity);
                entity = mul(translation({0.0, (baby ? 0.5 : 1.3) * f, 0.0}), entity);
            }
            if (pose.roll > 0.0f) {  // four quarter turns of 8 ticks (90 degrees in 7, then a tick's rest), lifted by h+0.2 on its side, h-0.2 upside down
                // ponytail: the lift goes straight between the quarters, not getAngle's easing within each
                const double t = static_cast<double>(pose.roll), h = baby ? 0.3 : 0.8;
                const int q = std::min(3, static_cast<int>(t / 8.0));
                const double a = q * 90.0 + std::min(90.0, (t - q * 8.0) * 90.0 / 7.0);
                const double lift[5] = {0.0, h + 0.2, h - 0.2, h + 0.2, 0.0};
                const double y = lift[q] + (lift[q + 1] - lift[q]) * (a - q * 90.0) / 90.0;
                entity = mul(translation({0.0, y, 0.0}), mul(rotX(-a * static_cast<double>(kDegrees)), entity));
            }
        }
        if (pose.sleepYaw >= 0.0f) {  // LivingEntityRenderer.setupRotations, sleeping: along the bed, on its back
            entity = mul(rotY(270.0 * static_cast<double>(kDegrees)), entity);
            entity = mul(rotZ(90.0 * static_cast<double>(kDegrees)), entity);
            entity = mul(rotY(static_cast<double>(pose.sleepYaw) * static_cast<double>(kDegrees)), entity);
        } else if (pose.death > 0.0f && loaded.kind != 'D') {  // LivingEntityRenderer.setupRotations: down on its side over the first second
            const float f = std::min(std::sqrt(std::min((pose.death - 1.0f) / 20.0f * 1.6f, 1.6f)), 1.0f);
            entity = mul(rotZ(static_cast<double>(f) * 90.0 * static_cast<double>(kDegrees)), entity);
        }
        if (pose.sleepYaw < 0.0f) entity = mul(rotY((180.0 - static_cast<double>(pose.bodyYaw)) * static_cast<double>(kDegrees)), entity);
        if (type == "shulker" && pose.attachFace != 0) {  // ShulkerRenderer.setupRotations: turned about its middle onto the side it clings to
            static constexpr double kTurn[6][2] = {{0, 0}, {180, 0}, {90, 0}, {-90, 0}, {0, -90}, {0, 90}};  // (about x, about z)
            const auto& t = kTurn[std::clamp(pose.attachFace, 0, 5)];
            entity = mul(translation({0.0, -0.5, 0.0}), entity);
            entity = mul(rotZ(t[1] * static_cast<double>(kDegrees)), mul(rotX(t[0] * static_cast<double>(kDegrees)), entity));
            entity = mul(translation({0.0, 0.5, 0.0}), entity);
        }
    }
    entity = mul(translation({pose.position[0] - cam[0], pose.position[1] - cam[1], pose.position[2] - cam[2]}), entity);
    if (hands != nullptr && (loaded.kind == 'a' || loaded.kind == 'b' || loaded.kind == 'S' || type == "vex" || type == "allay")) {  // ItemInHandLayer: the arms as they are posed (the same as PlayerBodyRenderer's)
        const EntityPart* rightArm = model.find("right_arm");
        const EntityPart* leftArm = model.find("left_arm");
        if (rightArm != nullptr && leftArm != nullptr) {
            const auto column = [](const Xf& f, std::array<double, 16>& out) {
                for (int c = 0; c < 3; ++c) {
                    for (int r = 0; r < 3; ++r) out[static_cast<std::size_t>(c * 4 + r)] = f.m[r][c];
                    out[static_cast<std::size_t>(c * 4 + 3)] = 0.0;
                }
                out[12] = f.t.x;
                out[13] = f.t.y;
                out[14] = f.t.z;
                out[15] = 1.0;
            };
            Xf root = mul(entity, partTransform(model));
            if (type == "vex" || type == "allay") {  // (VexModel, AllayModel: the arms hang from root, then body)
                if (const EntityPart* r = model.find("root")) root = mul(root, partTransform(*r));
                if (const EntityPart* b = model.find("body")) root = mul(root, partTransform(*b));
            }
            column(mul(root, partTransform(*rightArm)), hands->right);
            column(mul(root, partTransform(*leftArm)), hands->left);
            hands->valid = true;
            if (const EntityPart* head = model.find("head")) {
                column(mul(root, partTransform(*head)), hands->head);
                hands->hasHead = true;
            }
        }
    }
    if (hands != nullptr && (type == "fox" || type == "panda")) {  // FoxHeldItemLayer: in its mouth (the head's place); PandaHoldsItemLayer: the model's own space
        if (const EntityPart* head = model.find("head")) {
            const Xf f = type == "panda" ? entity : mul(mul(entity, partTransform(model)), partTransform(*head));
            for (int c = 0; c < 3; ++c) {
                for (int r = 0; r < 3; ++r) hands->head[static_cast<std::size_t>(c * 4 + r)] = f.m[r][c];
                hands->head[static_cast<std::size_t>(c * 4 + 3)] = 0.0;
            }
            hands->head[12] = f.t.x;
            hands->head[13] = f.t.y;
            hands->head[14] = f.t.z;
            hands->head[15] = 1.0;
            hands->hasHead = true;
        }
    }
    const std::array<bool, 7> all = {true, true, true, true, true, true, true};
    static std::vector<Vertex> vertices;  // (kept: made anew for every mob and frame, 24 KB in one piece, it failed on a full Wii heap and the rest of the world was not drawn)
    vertices.clear();
    vertices.reserve(1024);
    if (pose.animation != nullptr) applyKeyframes(model, *pose.animation, pose.animationSeconds);  // (WardenModel.setupAnim: this.animate(...))
    if (pose.animation2 != nullptr) applyKeyframes(model, *pose.animation2, pose.animation2Seconds);
    collect(model, Xf{}, entity, all, vertices);
    if (vertices.empty()) return;

    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, pose.light[0], pose.light[1], pose.light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(shader_.uniform("uFogColor"), entity_draw::fogState.color[0], entity_draw::fogState.color[1], entity_draw::fogState.color[2]);
    gl::Uniform4f(shader_.uniform("uFog"), entity_draw::fogState.start, entity_draw::fogState.end, entity_draw::fogState.envStart, entity_draw::fogState.envEnd);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture, float r, float g, float b) {
        if (list.empty()) return;
        texture.bind(0);
        gl::Uniform3f(uTint_, r, g, b);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    // The game's red over a mob that was hit (OverlayTexture: 30% red, as long as its hurt time runs, and while it dies): the shader mixes it into what is lit.
    gl::Uniform1f(uHurt_, pose.hurt > 0.0f ? 1.0f : 0.0f);
    const std::string ownName = babyPicture(pose.texture), collarName = babyPicture(pose.collar), overlayName = babyPicture(pose.overlay);
    const Texture2D* own = ownName.empty() ? nullptr : entityTexture(ownName);
    if (own == nullptr && !ownName.empty() && reading_.pending(ownName.find(':') == std::string::npos ? "entity/" + ownName : ownName)) return gl::BindVertexArray(0);  // (not in another's coat meanwhile)
    if (pose.glowing) {  // (kept for the outline pass: renderGlowOutlines)
        Glow g;
        g.texture = own != nullptr ? own : loaded.texture.get();
        g.body.reserve(vertices.size());
        for (const Vertex& v : vertices) g.body.push_back({v.x, v.y, v.z, v.u, v.v, v.shade});
        glow_.push_back(std::move(g));
    }
    // (DyeColor.getTextureDiffuseColor, by dye id: a tropical fish's colours)
    static const std::uint32_t kDyeDiffuse[16] = {0xF9FFFE, 0xF9801D, 0xC74EBD, 0x3AB3DA, 0xFED83D, 0x80C71F, 0xF38BAA, 0x474F52,
                                                  0x9D9D97, 0x169C9C, 0x8932B8, 0x3C44AA, 0x835432, 0x5E7C16, 0xB02E26, 0x1D1D21};
    const auto dyeDraw = [&](const std::vector<Vertex>& list, const Texture2D& texture, int dye) {
        const std::uint32_t rgb = dye >= 0 && dye < 16 ? kDyeDiffuse[dye] : 0xFFFFFFu;
        draw(list, texture, static_cast<float>(rgb >> 16 & 255) / 255.0f, static_cast<float>(rgb >> 8 & 255) / 255.0f, static_cast<float>(rgb & 255) / 255.0f);
    };
    if (!pose.bodyHidden) dyeDraw(vertices, own != nullptr ? *own : *loaded.texture, pose.tint);
    if (!pose.pattern.empty() && loaded.ropes && type.starts_with("tropical_fish")) {
        if (const Texture2D* texture = entityTexture(pose.pattern)) {
            EntityPart worn = *loaded.ropes;
            copyPose(worn, model);
            std::vector<Vertex> list;
            collect(worn, Xf{}, entity, all, list);
            dyeDraw(list, *texture, pose.patternTint);
        }
    }
    if (const Texture2D* texture = loaded.clothes && !pose.bodyHidden ? entityTexture(loaded.clothesTexture) : nullptr) {
        EntityPart worn = *loaded.clothes;
        copyPose(worn, model);
        std::vector<Vertex> list;
        collect(worn, Xf{}, entity, all, list);
        draw(list, *texture, 1.0f, 1.0f, 1.0f);
    }
    // (the layers that copy the body model leave out an invisible one: the collar, an overlay and the wool; armour, eyes and items are drawn)
    static constexpr std::uint32_t kCollar[16] = {0xF9FFFE, 0xF9801D, 0xC74EBD, 0x3AB3DA, 0xFED83D, 0x80C71F, 0xF38BAA, 0x474F52,
                                                  0x9D9D97, 0x169C9C, 0x8932B8, 0x3C44AA, 0x835432, 0x5E7C16, 0xB02E26, 0x1D1D21};  // (DyeColor.getTextureDiffuseColor)
    const std::uint32_t band = kCollar[std::clamp(pose.collarColor, 0, 15)];
    if (const Texture2D* collar = collarName.empty() || pose.bodyHidden ? nullptr : entityTexture(collarName)) draw(vertices, *collar, static_cast<float>(band >> 16 & 255) / 255.0f, static_cast<float>(band >> 8 & 255) / 255.0f, static_cast<float>(band & 255) / 255.0f);  // (DyeColor.RED 0xB02E26)
    if (const Texture2D* overlay = overlayName.empty() || pose.bodyHidden ? nullptr : entityTexture(overlayName)) draw(vertices, *overlay, 1.0f, 1.0f, 1.0f);
    if (const Texture2D* swirl = pose.swirl.empty() ? nullptr : entityTexture(pose.swirl)) {  // EnergySwirlLayer: the Wither's armour, a charged creeper's
        const float t = pose.swirlTime * 0.01f;
        std::vector<Vertex> list = vertices;
        for (Vertex& v : list) v.u += t, v.v += t;
        swirl->bind(0);
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
        gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_T, static_cast<gl::GLint>(gl::REPEAT));
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::ONE, gl::ONE, gl::ONE, gl::ONE);
        gl::DepthFunc(gl::LEQUAL);
        gl::DepthMask(0);
        draw(list, *swirl, 0.5f, 0.5f, 0.5f);
        gl::DepthMask(1);
        gl::DepthFunc(gl::LEQUAL);  // (as the world leaves it: LESS hid the collars and layers of every mob drawn after)
        gl::Disable(gl::BLEND);
    }
    {  // EyesLayer, BreezeEyesLayer, WardenEmissiveLayer: what shines in the dark, over the same model (or the parts of it that have a model of their own)
        const char* shine = type == "spider" || type == "cave_spider" ? "spider/spider_eyes" : type == "enderman" ? "enderman/enderman_eyes" : type == "phantom" ? "phantom/phantom_eyes"
                          : type == "breeze" ? "breeze/breeze_eyes" : type == "creaking" && pose.angry ? "creaking/creaking_eyes" : type == "warden" ? "warden/warden_bioluminescent_layer" : nullptr;
        // ponytail: the warden's heart and its pulsating spots do not beat
        if (const Texture2D* texture = shine != nullptr ? entityTexture(shine) : nullptr) {
            std::vector<Vertex> own;
            if (loaded.eyes) {
                EntityPart eyes = *loaded.eyes;
                copyPose(eyes, model);
                collect(eyes, Xf{}, entity, all, own);
            }
            gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
            gl::DepthFunc(gl::LEQUAL);
            draw(loaded.eyes ? own : vertices, *texture, 1.0f, 1.0f, 1.0f);
            gl::Uniform3f(uLight_, pose.light[0], pose.light[1], pose.light[2]);
        }
    }
    if (loaded.wind) {  // BreezeWindLayer: the whirl under it, its picture sliding round
        if (const Texture2D* wind = entityTexture("breeze/breeze_wind")) {
            EntityPart whirl = *loaded.wind;
            copyPose(whirl, model);
            std::vector<Vertex> list;
            collect(whirl, Xf{}, entity, all, list);
            const float slide = static_cast<float>(std::fmod(pose.ageTicks * 0.02, 1.0));
            for (Vertex& v : list) v.u += slide;
            wind->bind(0);
            gl::TexParameteri(gl::TEXTURE_2D, gl::TEXTURE_WRAP_S, static_cast<gl::GLint>(gl::REPEAT));
            gl::Enable(gl::BLEND);
            gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
            draw(list, *wind, 1.0f, 1.0f, 1.0f);
            gl::Disable(gl::BLEND);
        }
    }
    for (const std::string& layer : pose.layers) {
        const std::string name = babyPicture(layer);
        if (const Texture2D* t = name.empty() ? nullptr : entityTexture(name)) draw(vertices, *t, 1.0f, 1.0f, 1.0f);
    }
    if (type == "iron_golem" && pose.offerFlower > 0) {  // IronGolemFlowerLayer: the poppy's cross, half size, in the right hand, its stem pointing along the arm's front
        const EntityPart* arm = model.find("right_arm");
        if (const Texture2D* poppy = entityTexture("block/poppy"); arm != nullptr && poppy != nullptr) {
            // (the block's corner at (-19, 17, -15)/16 from the arm's pivot, halved round its middle and turned -90 degrees about x: block (x, y, z) -> (x, z, -y))
            const auto at = [](float x, float y, float z, float u, float v) { return std::array<float, 5>{-11.0f + (x - 0.5f) * 8.0f, 25.0f + (z - 0.5f) * 8.0f, -7.0f - (y - 0.5f) * 8.0f, u, v}; };
            constexpr float a = 0.8f / 16.0f, b = 15.2f / 16.0f;  // (the cross model's diagonals)
            EntityPart flower = *arm;
            flower.children.clear();
            EntityPolygon q1, q2;
            q1.vertex = {at(a, 1, a, 0, 0), at(b, 1, b, 1, 0), at(b, 0, b, 1, 1), at(a, 0, a, 0, 1)};
            q2.vertex = {at(a, 1, b, 0, 0), at(b, 1, a, 1, 0), at(b, 0, a, 1, 1), at(a, 0, b, 0, 1)};
            q1.normal = {0.0f, -1.0f, 0.0f};  // (lit as if from above, like a plant)
            q2.normal = q1.normal;
            flower.polygons = {q1, q2};
            std::vector<Vertex> list;
            collect(flower, partTransform(model), entity, all, list);
            draw(list, *poppy, 1.0f, 1.0f, 1.0f);
        }
    }
    if (type == "copper_golem" && pose.poppy) {  // CopperGolemRenderer's BlockDecorationLayer: the poppy stands on its antenna
        Xf root = partTransform(model);
        EntityPart* at = &model;
        for (const char* name : {"root", "body"}) {
            if (EntityPart* next = at->find(name)) root = mul(root, partTransform(*next)), at = next;
        }
        if (const Texture2D* poppy = entityTexture("block/poppy"); at->find("head") != nullptr && poppy != nullptr) {
            const auto p = [](float x, float y, float z, float u, float v) { return std::array<float, 5>{8.0f - 16.0f * x, -12.0f - 16.0f * y, 16.0f * z - 8.0f, u, v}; };
            constexpr float a = 0.8f / 16.0f, b = 15.2f / 16.0f;
            EntityPart flower = *at->find("head");
            flower.children.clear();
            EntityPolygon q1, q2;
            q1.vertex = {p(a, 1, a, 0, 0), p(b, 1, b, 1, 0), p(b, 0, b, 1, 1), p(a, 0, a, 0, 1)};
            q2.vertex = {p(a, 1, b, 0, 0), p(b, 1, a, 1, 0), p(b, 0, a, 1, 1), p(a, 0, b, 0, 1)};
            q1.normal = q2.normal = {0.0f, -1.0f, 0.0f};
            flower.polygons = {q1, q2};
            std::vector<Vertex> list;
            collect(flower, root, entity, all, list);
            draw(list, *poppy, 1.0f, 1.0f, 1.0f);
        }
    }
    if (type == "snow_golem" && !pose.sheared) {  // SnowGolemHeadLayer: a carved pumpkin of 10/16 on the head, 5.5/16 up from its pivot, its face forward
        const EntityPart* head = model.find("head");
        const Texture2D* side = entityTexture("block/pumpkin_side");
        const Texture2D* top = entityTexture("block/pumpkin_top");
        const Texture2D* face = entityTexture("block/carved_pumpkin");
        if (head != nullptr && side != nullptr && top != nullptr && face != nullptr) {
            constexpr float x0 = -5.0f, x1 = 5.0f, y0 = -10.5f, y1 = -0.5f, z0 = -5.0f, z1 = 5.0f;  // (the model's y runs down: y0 is the top)
            const auto quad = [](std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> c, std::array<float, 3> d, std::array<float, 3> n) {
                EntityPolygon q;
                q.vertex = {{{a[0], a[1], a[2], 0.0f, 0.0f}, {b[0], b[1], b[2], 1.0f, 0.0f}, {c[0], c[1], c[2], 1.0f, 1.0f}, {d[0], d[1], d[2], 0.0f, 1.0f}}};
                q.normal = n;
                return q;
            };
            EntityPart sides = *head, ends = *head, front = *head;  // (the head's pose, one part per picture)
            sides.children.clear();
            sides.polygons = {quad({x1, y0, z1}, {x0, y0, z1}, {x0, y1, z1}, {x1, y1, z1}, {0, 0, 1}), quad({x0, y0, z1}, {x0, y0, z0}, {x0, y1, z0}, {x0, y1, z1}, {-1, 0, 0}),
                              quad({x1, y0, z0}, {x1, y0, z1}, {x1, y1, z1}, {x1, y1, z0}, {1, 0, 0})};
            ends.children.clear();
            ends.polygons = {quad({x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}, {0, -1, 0}), quad({x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}, {0, 1, 0})};
            front.children.clear();
            front.polygons = {quad({x0, y0, z0}, {x1, y0, z0}, {x1, y1, z0}, {x0, y1, z0}, {0, 0, -1})};
            const Xf root = partTransform(model);
            for (const auto& [part, texture] : {std::pair{&sides, side}, std::pair{&ends, top}, std::pair{&front, face}}) {
                std::vector<Vertex> list;
                collect(*part, root, entity, all, list);
                draw(list, *texture, 1.0f, 1.0f, 1.0f);
            }
        }
    }
    if (loaded.wool && loaded.woolTexture && !pose.sheared && !pose.bodyHidden) {
        EntityPart fleece = *loaded.wool;
        copyPose(fleece, model);
        std::vector<Vertex> list;
        collect(fleece, Xf{}, entity, all, list);
        // Sheep.COLOR_BY_DYE: white is 0xE6E6E6 (-1644826), every other dye its texture diffuse colour at three quarters.
        static const std::uint32_t kDiffuse[16] = {0xF9FFFE, 0xF9801D, 0xC74EBD, 0x3AB3DA, 0xFED83D, 0x80C71F, 0xF38BAA, 0x474F52,
                                                   0x9D9D97, 0x169C9C, 0x8932B8, 0x3C44AA, 0x835432, 0x5E7C16, 0xB02E26, 0x1D1D21};
        const auto dyed = [](int c) {
            const std::uint32_t rgb = c == 0 ? 0xE6E6E6u : kDiffuse[c];
            const float k = c == 0 ? 1.0f / 255.0f : 0.75f / 255.0f;
            return std::array<float, 3>{static_cast<float>((rgb >> 16) & 0xFF) * k, static_cast<float>((rgb >> 8) & 0xFF) * k, static_cast<float>(rgb & 0xFF) * k};
        };
        std::array<float, 3> wool = dyed(std::clamp(pose.woolColor, 0, 15));
        if (pose.rainbow >= 0.0f) {  // (SheepWoolLayer: named jeb_, a colour to the next every 25 ticks)
            const float at = pose.rainbow / 25.0f, part = at - std::floor(at);
            const int now = static_cast<int>(at) % 16;
            const auto a = dyed(now), b = dyed((now + 1) % 16);
            for (std::size_t i = 0; i < 3; ++i) wool[i] = a[i] + (b[i] - a[i]) * part;
        }
        draw(list, *loaded.woolTexture, wool[0], wool[1], wool[2]);
    }
    for (std::size_t slot = 0; slot < 4; ++slot) {  // the armour worn, each layer in the body's pose (leather undyed brown with its overlay)
        const std::string& item = pose.armor[slot];
        const std::size_t cut = item.rfind('_');
        if (item.empty() || !loaded.armor[slot] || cut == std::string::npos) continue;
        std::string material = item.substr(0, cut);
        if (material == "golden") material = "gold";
        if (material == "turtle") material = "turtle_scute";
        const char* layer = slot == 2 ? "humanoid_leggings" : "humanoid";
        const Texture2D* texture = armorTexture(layer, material);
        if (texture == nullptr) continue;
        EntityPart worn = *loaded.armor[slot];
        copyPose(worn, model);
        std::vector<Vertex> list;
        collect(worn, Xf{}, entity, all, list);
        const bool leather = material == "leather";
        const int dye = leather ? (pose.armorTint[slot] >= 0 ? pose.armorTint[slot] : 0xA06540) : 0xFFFFFF;  // (0xA06540: the colour of undyed leather)
        draw(list, *texture, static_cast<float>(dye >> 16 & 255) / 255.0f, static_cast<float>(dye >> 8 & 255) / 255.0f, static_cast<float>(dye & 255) / 255.0f);
        if (leather) {
            if (const Texture2D* overlay = armorTexture(layer, "leather_overlay")) draw(list, *overlay, 1.0f, 1.0f, 1.0f);
        }
        if (!pose.armorTrim[slot].empty()) {
            if (const Texture2D* trim = trimTexture(armorTextures_, *resources_, layer, pose.armorTrim[slot], material)) draw(list, *trim, 1.0f, 1.0f, 1.0f);
        }
        if (pose.armorFoil[slot]) {
            if (!glintTried_) glint_ = loadGlint(*resources_, "enchanted_glint_armor");
            glintTried_ = true;
            drawArmorGlint(std::move(list), glint_, uLight_, uHurt_, pose.light, pose.hurt > 0.0f ? 1.0f : 0.0f, draw);
        }
    }
    if (pose.armor[1] == "elytra") {  // WingsLayer: two sixteenths behind the body, folded. ponytail: a mob's never spread (it hardly ever glides)
        if (!wingsTried_) {
            std::string wingError;
            wings_ = loadEntityModel(dataDir_, "minecraft:elytra#main", wingError);
            babyWings_ = loadEntityModel(dataDir_, "minecraft:elytra_baby#main", wingError);
            wingsTried_ = true;
        }
        const auto& model = baby || (loaded.kind == 'S' && (pose.standFlags & 1) != 0) ? babyWings_ : wings_;
        const Texture2D* texture = model && loaded.armor[1] ? entityTexture("equipment/wings/elytra") : nullptr;
        if (texture != nullptr) {
            EntityPart wings = *model;
            if (EntityPart* left = wings.find("left_wing")) left->rotation = {0.2617994f, 0.0f, -0.2617994f};
            if (EntityPart* right = wings.find("right_wing")) right->rotation = {0.2617994f, 0.0f, 0.2617994f};
            std::vector<Vertex> list;
            collect(wings, Xf{}, mul(entity, translation({0.0, 0.0, 0.125})), all, list);
            draw(list, *texture, 1.0f, 1.0f, 1.0f);
        }
    }
    if (pose.saddle && loaded.saddle) {
        if (const Texture2D* texture = entityTexture("equipment/" + (type.find("nautilus") != std::string::npos ? std::string("nautilus") : type) + "_saddle/saddle")) {
            EntityPart saddle = *loaded.saddle;
            copyPose(saddle, model);
            std::vector<Vertex> list;
            collect(saddle, Xf{}, entity, all, list);
            draw(list, *texture, 1.0f, 1.0f, 1.0f);
        }
    }
    if (pose.body.ends_with("_harness") && loaded.harness) {  // (equipment/happy_ghast_body/<colour>_harness)
        if (const Texture2D* texture = entityTexture("equipment/happy_ghast_body/" + pose.body)) {
            EntityPart worn = *loaded.harness;
            copyPose(worn, model);
            std::vector<Vertex> list;
            collect(worn, Xf{}, entity, all, list);
            draw(list, *texture, 1.0f, 1.0f, 1.0f);
        }
    }
    if (pose.ropes && pose.body.ends_with("_harness") && loaded.ropes) {  // RopesLayer
        if (const Texture2D* texture = entityTexture("ghast/happy_ghast_ropes")) {
            EntityPart worn = *loaded.ropes;
            copyPose(worn, model);
            std::vector<Vertex> list;
            collect(worn, Xf{}, entity, all, list);
            draw(list, *texture, 1.0f, 1.0f, 1.0f);
        }
    }
    if (pose.body == "wolf_armor" && loaded.bodyLayer) {  // the armour, its dyed part, and the cracks of its wear
        EntityPart worn = *loaded.bodyLayer;
        copyPose(worn, model);
        std::vector<Vertex> list;
        collect(worn, Xf{}, entity, all, list);
        if (const Texture2D* texture = entityTexture("equipment/wolf_body/armadillo_scute")) draw(list, *texture, 1.0f, 1.0f, 1.0f);
        if (const Texture2D* dyed = pose.bodyTint >= 0 ? entityTexture("equipment/wolf_body/armadillo_scute_overlay") : nullptr)
            draw(list, *dyed, static_cast<float>(pose.bodyTint >> 16 & 255) / 255.0f, static_cast<float>(pose.bodyTint >> 8 & 255) / 255.0f, static_cast<float>(pose.bodyTint & 255) / 255.0f);
        static const char* const kCracks[4] = {"", "low", "medium", "high"};
        if (const Texture2D* cracks = pose.bodyCrack > 0 ? entityTexture(std::string("wolf/wolf_armor_crackiness_") + kCracks[pose.bodyCrack]) : nullptr) draw(list, *cracks, 1.0f, 1.0f, 1.0f);
    } else if (pose.body.ends_with("_nautilus_armor") && loaded.bodyLayer) {
        std::string material = pose.body.substr(0, pose.body.size() - 15);
        if (material == "golden") material = "gold";
        if (const Texture2D* texture = entityTexture("equipment/nautilus_body/" + material)) {
            EntityPart worn = *loaded.bodyLayer;
            copyPose(worn, model);
            std::vector<Vertex> list;
            collect(worn, Xf{}, entity, all, list);
            draw(list, *texture, 1.0f, 1.0f, 1.0f);
        }
    } else if (!pose.body.empty() && loaded.bodyLayer) {  // horse armour (leather dyed, brown undyed, with its overlay) or a llama's carpet
        const bool horse = type == "horse";
        const std::string& item = pose.body;
        std::string material = item.substr(0, item.size() - (horse ? 12 : 7));  // (iron_horse_armor -> iron, red_carpet -> red)
        if (material == "golden") material = "gold";
        if (const Texture2D* texture = entityTexture(std::string("equipment/") + (horse ? "horse_body/" : "llama_body/") + material)) {
            EntityPart worn = *loaded.bodyLayer;
            copyPose(worn, model);
            if (!pose.chested) dropChests(worn);
            std::vector<Vertex> list;
            collect(worn, Xf{}, entity, all, list);
            const bool leather = horse && material == "leather";
            const int tint = leather ? (pose.bodyTint >= 0 ? pose.bodyTint : 0xA06540) : 0xFFFFFF;
            draw(list, *texture, static_cast<float>(tint >> 16 & 255) / 255.0f, static_cast<float>(tint >> 8 & 255) / 255.0f, static_cast<float>(tint & 255) / 255.0f);
            if (leather) {
                if (const Texture2D* overlay = entityTexture("equipment/horse_body/leather_overlay")) draw(list, *overlay, 1.0f, 1.0f, 1.0f);
            }
        }
    }
    if (loaded.outer) {  // (blended, after the core)
        EntityPart jelly = *loaded.outer;
        std::vector<Vertex> list;
        collect(jelly, Xf{}, entity, all, list);
        gl::Enable(gl::BLEND);
        gl::BlendFuncSeparate(gl::SRC_ALPHA, gl::ONE_MINUS_SRC_ALPHA, gl::ONE, gl::ONE_MINUS_SRC_ALPHA);
        const Texture2D* own = loaded.outerTexture.empty() ? nullptr : entityTexture(loaded.outerTexture);
        draw(list, own != nullptr ? *own : *loaded.texture, 1.0f, 1.0f, 1.0f);
        gl::Disable(gl::BLEND);
    }
    gl::BindVertexArray(0);
}

const Texture2D* MobRenderer::picture(Pictures& kept, const std::string& key, const std::string& path) {
    if (const auto it = kept.find(key); it != kept.end()) return it->second.get();
    const auto read = reading_.take(cardReader_, path, [path, resources = resources_] {
        const ResourceLocation at = ResourceLocation::parse(path);  // (a resource pack's own: "ns:...")
        const auto bytes = resources->readBytes(ResourceLocation(at.ns, "textures/" + at.path + ".png"));
        return bytes ? decodePng(*bytes) : std::nullopt;
    });
    if (!read) return nullptr;
    const std::optional<Image>& image = *read;
    return kept.emplace(key, image && !image->empty() ? std::make_unique<Texture2D>(*image, FilterMode::Nearest) : nullptr).first->second.get();
}

const Texture2D* MobRenderer::entityTexture(const std::string& key) {
    // (A block's picture: the snow golem's pumpkin. "ns:entity/...": a data pack's variant, its asset id as it stands.)
    return picture(armorTextures_, key, (key.starts_with("block/") || key.find(':') != std::string::npos ? "" : "entity/") + key);
}

// The model of an item frame (block/template_item_frame: a few boxes; template_item_frame_map, flat and full size, holding a map) with its two
// pictures, read the first time one is drawn.
void MobRenderer::loadFrame(FrameModel& frame, bool glow, bool map) {
    frame.tried = true;
    const auto text = [&](const std::string& path) { return resources_->readText(ResourceLocation("minecraft", path)); };
    const std::string suffix = map ? "_map.json" : ".json";
    const auto own = text(std::string("models/block/") + (glow ? "glow_item_frame" : "item_frame") + suffix);
    const auto shape = text("models/block/template_item_frame" + suffix);
    if (!own || !shape) return;
    const nlohmann::json ownJson = nlohmann::json::parse(*own, nullptr, false), shapeJson = nlohmann::json::parse(*shape, nullptr, false);
    if (!ownJson.is_object() || !shapeJson.is_object() || !ownJson.contains("textures") || !shapeJson.contains("elements")) return;
    const auto picture = [&](const char* name) -> std::unique_ptr<Texture2D> {
        if (!ownJson["textures"].contains(name) || !ownJson["textures"][name].is_string()) return nullptr;
        std::string path = ownJson["textures"][name].get<std::string>();
        if (path.compare(0, 10, "minecraft:") == 0) path.erase(0, 10);
        const auto bytes = resources_->readBytes(ResourceLocation("minecraft", "textures/" + path + ".png"));
        const auto image = bytes ? decodePng(*bytes) : std::nullopt;
        return image ? std::make_unique<Texture2D>(*image, FilterMode::Nearest) : nullptr;
    };
    frame.wood = picture("wood");
    frame.back = picture("back");
    if (!frame.wood || !frame.back) return;
    for (const nlohmann::json& element : shapeJson["elements"]) {
        const float x0 = element["from"][0].get<float>(), y0 = element["from"][1].get<float>(), z0 = element["from"][2].get<float>();
        const float x1 = element["to"][0].get<float>(), y1 = element["to"][1].get<float>(), z1 = element["to"][2].get<float>();
        for (const auto& [name, face] : element["faces"].items()) {
            FrameFace f;
            f.back = face.value("texture", std::string()) == "#back";
            const float u0 = face["uv"][0].get<float>() / 16.0f, v0 = face["uv"][1].get<float>() / 16.0f, u1 = face["uv"][2].get<float>() / 16.0f, v1 = face["uv"][3].get<float>() / 16.0f;
            // the corners as someone outside the face sees them: top left, top right, bottom right, bottom left
            std::array<std::array<float, 3>, 4> c{};
            if (name == "north") c = {{{x1, y1, z0}, {x0, y1, z0}, {x0, y0, z0}, {x1, y0, z0}}};
            else if (name == "south") c = {{{x0, y1, z1}, {x1, y1, z1}, {x1, y0, z1}, {x0, y0, z1}}};
            else if (name == "west") c = {{{x0, y1, z0}, {x0, y1, z1}, {x0, y0, z1}, {x0, y0, z0}}};
            else if (name == "east") c = {{{x1, y1, z1}, {x1, y1, z0}, {x1, y0, z0}, {x1, y0, z1}}};
            else if (name == "up") c = {{{x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}}};
            else if (name == "down") c = {{{x0, y0, z1}, {x1, y0, z1}, {x1, y0, z0}, {x0, y0, z0}}};
            else continue;
            const float us[4] = {u0, u1, u1, u0}, vs[4] = {v0, v0, v1, v1};
            for (std::size_t i = 0; i < 4; ++i) f.v[i] = {c[i][0], c[i][1], c[i][2], us[i], vs[i]};
            frame.faces.push_back(f);
        }
    }
    frame.ok = !frame.faces.empty();
}

void MobRenderer::renderItemFrame(const Matrix4f& viewProj, const std::array<double, 3>& cam, bool glow, const std::array<double, 3>& position, float yaw, const Texture2D* icon, int rotation,
                                  const std::array<float, 3>& light, double iconHalf, float pitch) {
    const bool map = iconHalf >= 0.5;
    FrameModel& frame = map ? (glow ? glowMapFrame_ : plainMapFrame_) : (glow ? glowFrame_ : plainFrame_);
    if (!frame.tried) loadFrame(frame, glow, map);
    if (!frame.ok) return;
    // ItemFrameRenderer: the model's block is centred 0.46875 in front of the entity (the entity is the middle of the frame's plane, against what it hangs on),
    // turned by xRot (a floor or ceiling frame) and then by 180 - yaw
    const double radians = static_cast<double>(yaw) * static_cast<double>(kDegrees), up = -static_cast<double>(pitch) / 90.0;
    const double out[3] = {up != 0.0 ? 0.0 : -std::sin(radians), up, up != 0.0 ? 0.0 : std::cos(radians)};
    const Xf place = mul(translation({position[0] - cam[0] + out[0] * 0.46875, position[1] - cam[1] + out[1] * 0.46875, position[2] - cam[2] + out[2] * 0.46875}),
                         mul(rotX(static_cast<double>(pitch) * static_cast<double>(kDegrees)), rotY((180.0 - static_cast<double>(yaw)) * static_cast<double>(kDegrees))));
    std::vector<Vertex> wood, back;
    for (const FrameFace& face : frame.faces) {
        std::vector<Vertex>& list = face.back ? back : wood;
        Vertex v[4];
        for (std::size_t i = 0; i < 4; ++i) {
            const V3 p = apply(place, {(face.v[i][0] - 8.0) / 16.0, (face.v[i][1] - 8.0) / 16.0, (face.v[i][2] - 8.0) / 16.0});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), face.v[i][3], face.v[i][4], 1.0f};
        }
        list.insert(list.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    std::vector<Vertex> item;
    if (icon != nullptr) {  // the picture of the item, half a block square, a hair in front of the back panel and turned by the frame's rotation
        const Xf turn = mul(place, rotZ(static_cast<double>(rotation & 7) * 45.0 * static_cast<double>(kDegrees)));
        const double z = map ? 0.4375 - 1.0 / 128.0 : 0.4475;  // (a map: 0.4375 and a pixel of its 128 out, in front of the map frame's back at 15.001/16)
        const double h = iconHalf;
        const double corner[4][2] = {{h, h}, {-h, h}, {-h, -h}, {h, -h}};
        const float us[4] = {0.0f, 1.0f, 1.0f, 0.0f}, vs[4] = {0.0f, 0.0f, 1.0f, 1.0f};
        Vertex v[4];
        for (std::size_t i = 0; i < 4; ++i) {
            const V3 p = apply(turn, {corner[i][0], corner[i][1], z});
            v[i] = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z), us[i], vs[i], 1.0f};
        }
        item.insert(item.end(), {v[0], v[1], v[2], v[0], v[2], v[3]});
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(shader_.uniform("uFogColor"), entity_draw::fogState.color[0], entity_draw::fogState.color[1], entity_draw::fogState.color[2]);
    gl::Uniform4f(shader_.uniform("uFog"), entity_draw::fogState.start, entity_draw::fogState.end, entity_draw::fogState.envStart, entity_draw::fogState.envEnd);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture) {
        if (list.empty()) return;
        texture.bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    draw(wood, *frame.wood);
    draw(back, *frame.back);
    if (icon != nullptr) draw(item, *icon);
    gl::BindVertexArray(0);
}

// EntityRenderDispatcher.renderFlame: the layers of flames face the camera, full bright, cutout (no blending), each picture at the frame its
// animation (one frame a tick) has reached.
void MobRenderer::renderFlame(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::array<double, 3>& position, float width, float height, double ageTicks) {
    const Texture2D* const fire[2] = {entityTexture("block/fire_0"), entityTexture("block/fire_1")};
    if (fire[0] == nullptr || fire[1] == nullptr) return;
    const double cx = position[0] - cam[0], cy = position[1] - cam[1], cz = position[2] - cam[2];
    // ponytail: the quads face the camera's position (atan2 of the way to the entity) rather than the camera's own yaw; they differ off the middle of the view only
    const double yaw = std::atan2(-cx, cz);
    const double fx = std::sin(yaw), fz = -std::cos(yaw);  // toward the camera
    const double rx = std::cos(yaw), rz = std::sin(yaw);
    std::vector<Vertex> lists[2];
    int index = 0;
    for (const FlameLayer& l : flameLayers(width, height)) {
        const Texture2D& t = *fire[index % 2];
        const int frames = std::max(1, t.height() / std::max(1, t.width()));
        const float frame = static_cast<float>(static_cast<long long>(ageTicks) % frames);
        const float v0 = frame / static_cast<float>(frames), v1 = (frame + 1.0f) / static_cast<float>(frames);
        const bool mirror = index / 2 % 2 != 0;
        const float u0 = mirror ? 1.0f : 0.0f, u1 = 1.0f - u0;
        const double top = l.y + 1.4 * width * 1.4;
        const auto at = [&](double x, double y, float u, float v) {
            return Vertex{static_cast<float>(cx + rx * x + fx * l.z), static_cast<float>(cy + y), static_cast<float>(cz + rz * x + fz * l.z), u, v, 1.0f};
        };
        const Vertex a = at(-l.half, l.y, u0, v1), b = at(l.half, l.y, u1, v1), c = at(l.half, top, u1, v0), d = at(-l.half, top, u0, v0);
        lists[index % 2].insert(lists[index % 2].end(), {a, b, c, a, c, d});
        ++index;
    }
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(shader_.uniform("uFogColor"), entity_draw::fogState.color[0], entity_draw::fogState.color[1], entity_draw::fogState.color[2]);
    gl::Uniform4f(shader_.uniform("uFog"), entity_draw::fogState.start, entity_draw::fogState.end, entity_draw::fogState.envStart, entity_draw::fogState.envEnd);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    for (int i = 0; i < 2; ++i) {
        if (lists[i].empty()) continue;
        fire[i]->bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(lists[i].size() * sizeof(Vertex)), lists[i].data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(lists[i].size()));
    }
    gl::BindVertexArray(0);
}

// A painting: the picture on a flat square of the painting's size, with the back picture on the other side. `position` is the middle of it (where the entity is), `yaw` the way it
// faces (0 faces south, a quarter turn at a time as the game turns paintings). Nothing is drawn for a picture the game's files do not have.
void MobRenderer::renderPainting(const Matrix4f& viewProj, const std::array<double, 3>& cam, const std::string& name, int widthBlocks, int heightBlocks, const std::array<double, 3>& position,
                                 float yaw, const std::array<float, 3>& light) {
    const auto textureOf = [&](const std::string& file) { return picture(paintingTextures_, file, "painting/" + file); };
    const Texture2D* front = textureOf(name);
    if (front == nullptr || widthBlocks <= 0 || heightBlocks <= 0) return;
    const Texture2D* back = textureOf("back");
    const double radians = static_cast<double>(yaw) * static_cast<double>(kDegrees);
    const double fx = -std::sin(radians), fz = std::cos(radians);   // the way it faces
    const double rx = std::cos(radians), rz = std::sin(radians);    // to the right of someone who looks at it
    const double hw = widthBlocks / 2.0, hh = heightBlocks / 2.0;
    const double cx = position[0] - cam[0], cy = position[1] - cam[1], cz = position[2] - cam[2];
    const auto quad = [&](double depth, bool flip) {
        std::vector<Vertex> v;
        const double ox = cx + fx * depth, oz = cz + fz * depth;
        const auto corner = [&](double sx, double sy, float u, float vv) {
            const double s = flip ? -sx : sx;
            return Vertex{static_cast<float>(ox + rx * s * hw), static_cast<float>(cy + sy * hh), static_cast<float>(oz + rz * s * hw), flip ? 1.0f - u : u, vv, 1.0f};
        };
        const Vertex a = corner(-1, 1, 0.0f, 0.0f), b = corner(1, 1, 1.0f, 0.0f), c = corner(1, -1, 1.0f, 1.0f), d = corner(-1, -1, 0.0f, 1.0f);
        v.insert(v.end(), {a, b, c, a, c, d});
        return v;
    };
    gl::Enable(gl::DEPTH_TEST);
    gl::Disable(gl::CULL_FACE);
    gl::Disable(gl::BLEND);
    shader_.use();
    gl::UniformMatrix4fv(uProj_, 1, 0, viewProj.m.data());
    gl::Uniform3f(uLight_, light[0], light[1], light[2]);
    gl::Uniform1i(uSkin_, 0);
    gl::Uniform3f(shader_.uniform("uFogColor"), entity_draw::fogState.color[0], entity_draw::fogState.color[1], entity_draw::fogState.color[2]);
    gl::Uniform4f(shader_.uniform("uFog"), entity_draw::fogState.start, entity_draw::fogState.end, entity_draw::fogState.envStart, entity_draw::fogState.envEnd);
    gl::Uniform3f(uTint_, 1.0f, 1.0f, 1.0f);
    gl::Uniform1f(uHurt_, 0.0f);
    gl::BindVertexArray(vao_);
    gl::BindBuffer(gl::ARRAY_BUFFER, vbo_);
    const auto draw = [&](const std::vector<Vertex>& list, const Texture2D& texture) {
        texture.bind(0);
        gl::BufferData(gl::ARRAY_BUFFER, static_cast<gl::GLsizeiptr>(list.size() * sizeof(Vertex)), list.data(), gl::STREAM_DRAW);
        gl::DrawArrays(gl::TRIANGLES, 0, static_cast<gl::GLsizei>(list.size()));
    };
    draw(quad(0.03125, false), *front);                       // the picture, on the front face (1/32 of a block out)
    if (back != nullptr) draw(quad(-0.03125, true), *back);   // the back
    gl::BindVertexArray(0);
}

}  // namespace falcon
