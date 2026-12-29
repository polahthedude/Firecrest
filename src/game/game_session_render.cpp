#include "falcon/net/session_auth.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/platform/second_screen.hpp"
#include "falcon/world/hazards.hpp"
#include "falcon/platform/control_schemes.hpp"
#include "falcon/game/control_hints.hpp"
#include "falcon/game/title_screen.hpp"
#include "falcon/ui/widgets.hpp"
#include "falcon/net/remote_looks.hpp"
#include "falcon/render/keyframe_animation.hpp"
#include "falcon/render/mob_pose.hpp"
#include "falcon/render/stereo.hpp"
#include "falcon/world/raycast.hpp"
#include "falcon/text/styled_text.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/version.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/util/frame_parts.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/worldgen/underground.hpp"

#include "falcon/assets/image.hpp"
#include "falcon/util/slow_part.hpp"
#include <algorithm>
#include <chrono>
#include <array>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <stdexcept>
#include <thread>

#include <GLFW/glfw3.h>

// GameSession: drawing the world, the HUD, the debug screen and the loading screen.

namespace falcon {
std::string legacyText(const StyledText& styled);  // (game_commands.cpp)

double GameSession::entityReach(double size) const {
    return size * 64.0 * std::clamp(renderDistance() / 8.0, 1.0, 2.5) * services_.options.entityDistanceScaling;
}

namespace {
// The shadow radius each kind's renderer gives it (the ones not named: 0.5).
float shadowRadius(std::string_view id) {
    struct Row {
        std::string_view id;
        float radius;
    };
    static constexpr Row kRows[] = {
        {"armor_stand", 0.0f}, {"shulker", 0.0f}, {"evoker_fangs", 0.0f}, {"leash_knot", 0.0f}, {"tadpole", 0.14f}, {"tropical_fish", 0.15f}, {"pufferfish", 0.2f}, {"bat", 0.25f},
        {"chicken", 0.3f}, {"cod", 0.3f}, {"parrot", 0.3f}, {"rabbit", 0.3f}, {"frog", 0.3f}, {"silverfish", 0.3f}, {"endermite", 0.3f}, {"vex", 0.3f}, {"cat", 0.4f},
        {"ocelot", 0.4f}, {"fox", 0.4f}, {"bee", 0.4f}, {"allay", 0.4f}, {"salmon", 0.4f}, {"armadillo", 0.4f}, {"cave_spider", 0.56f}, {"creaking", 0.6f}, {"pig", 0.7f},
        {"cow", 0.7f}, {"mooshroom", 0.7f}, {"sheep", 0.7f}, {"goat", 0.7f}, {"llama", 0.7f}, {"trader_llama", 0.7f}, {"iron_golem", 0.7f}, {"camel", 0.7f}, {"camel_husk", 0.7f},
        {"squid", 0.7f}, {"glow_squid", 0.7f}, {"dolphin", 0.7f}, {"turtle", 0.7f}, {"hoglin", 0.7f}, {"zoglin", 0.7f}, {"nautilus", 0.7f}, {"zombie_nautilus", 0.7f},
        {"horse", 0.75f}, {"donkey", 0.75f}, {"mule", 0.75f}, {"skeleton_horse", 0.75f}, {"zombie_horse", 0.75f}, {"phantom", 0.75f}, {"spider", 0.8f}, {"polar_bear", 0.9f},
        {"panda", 0.9f}, {"warden", 0.9f}, {"wither", 1.0f}, {"sniffer", 1.1f}, {"ravager", 1.1f}, {"elder_guardian", 1.2f}, {"ghast", 1.5f}, {"happy_ghast", 2.0f}, {"giant", 3.0f}};
    for (const Row& r : kRows) {
        if (r.id == id) return r.radius;
    }
    if (id.ends_with("boat") || id.ends_with("raft")) return 0.8f;
    if (id.ends_with("minecart")) return 0.7f;
    if (id.ends_with("arrow") || id.ends_with("trident") || id.ends_with("item_frame") || id == "painting" || id == "fishing_bobber" || id.ends_with("display") || id == "interaction" ||
        id == "marker" || id == "ominous_item_spawner" || id == "area_effect_cloud" || id == "lightning_bolt")
        return 0.0f;
    return 0.5f;
}
}  // namespace

void GameSession::renderShadows(const Camera& cam) {
    if (!services_.options.entityShadows) return;
    std::vector<Particles::Shadow> shadows;
    const double pt = partialTick_;
    const auto add = [&](double xo, double x, double yo, double y, double zo, double z, float radius, float strength) {
        const std::array<double, 3> at = {xo + (x - xo) * pt, yo + (y - yo) * pt, zo + (z - zo) * pt};
        const double dx = at[0] - cam.x, dy = at[1] - cam.y, dz = at[2] - cam.z;
        if (radius > 0.0f && dx * dx + dy * dy + dz * dz < 256.0) shadows.push_back({at, radius, strength});
    };
    if (mobSim_ && !remote_) {
        for (const Mob& m : mobSim_->mobs()) {
            if (m.inHive > 0 || m.shoulder != 0 || m.effects.level("invisibility") >= 0) continue;
            const float radius = m.size > 0 ? 0.25f * static_cast<float>(m.size) : shadowRadius(m.species->id) * (m.growth < 0 ? 0.5f : 1.0f);  // (slimes by their size)
            add(m.xo, m.x, m.yo, m.y, m.zo, m.z, radius, 1.0f);
        }
    }
    if (remote_) {
        for (const auto& [id, p] : remote_->players()) {
            if ((p.entityFlags & 32) != 0) continue;
            const std::string* type = remote_->isPlayerEntity(p) ? nullptr : remote_->mobName(p.type);
            if (type == nullptr && !remote_->isPlayerEntity(p)) continue;
            float radius = 0.5f;
            if (type != nullptr) {
                const int size = net::remoteSize(*type, p);
                radius = thrownItems_.count(p.type) != 0 ? 0.0f : size > 0 ? 0.25f * static_cast<float>(size) : shadowRadius(*type) * (net::remoteBaby(*type, p) ? 0.5f : 1.0f);
            }
            add(p.xo, p.x, p.yo, p.y, p.zo, p.z, radius, 1.0f);
        }
    }
    for (const ItemEntity& e : itemEntities_.items()) add(e.xo, e.x, e.yo, e.y, e.zo, e.z, 0.15f, 0.75f);
    for (const ExperienceOrb& o : orbs_.orbs()) add(o.xo, o.x, o.yo, o.y, o.zo, o.z, 0.15f, 0.75f);
    if (physics_) {
        for (const FallingBlock& e : physics_->fallingBlocks()) add(e.xo, e.x, e.yo, e.y, e.zo, e.z, 0.5f, 1.0f);
        for (const PrimedTnt& e : physics_->primedTnt()) add(e.xo, e.x, e.yo, e.y, e.zo, e.z, 0.5f, 1.0f);
    }
    if (perspective_ != 0 && body_ && info_.gameType != 3 && effects_.level("invisibility") < 0) add(player_.xo, player_.x, player_.yo, player_.y, player_.zo, player_.z, 0.5f, 1.0f);
    if (!shadows.empty()) particles_.renderShadows(renderer_, cam, shadows, renderer_.skyDarkSteps(), skyDimension() == 1 ? 0.1f : 0.0f);
}

// The mobs of a singleplayer world and what they shoot, drawn from where they were a tick ago to where they are.
void GameSession::renderLocalMobs(const std::array<double, 3>& camPos) {
    if (!mobSim_ || !mobs_ || remote_) return;
    const float partial = static_cast<float>(partialTick_);
    const auto wrap = [](float d) {
        d = std::fmod(d, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    const Matrix4f viewProj = renderer_.viewProjection();
    const double maxDist = static_cast<double>(shownDistance()) * 16.0;
    const double maxDistSq = maxDist * maxDist;
    const Frustum frustum = extractFrustum(viewProj);
    for (const Mob& m : mobSim_->mobs()) {
        // (a dying one is drawn falling over until it is removed; those removed at once have deathTime 100)
        if ((m.dead() && m.deathTime >= ((m.species->traits & kMobDragon) != 0 ? 200 : 20)) || !MobRenderer::supports(m.species->id)) continue;
        const bool hidden = m.effects.level("invisibility") >= 0 && m.effects.level("glowing") < 0;  // (an invisible one: no body, but its armour and flames)
        if (m.inHive > 0) continue;  // (a bee in its hive)
        if (m.id == camera_ && perspective_ == 0) continue;  // (a spectator looks through its eyes)
        if (m.shoulder != 0 && (perspective_ == 0 || !body_ || info_.gameType == 3)) continue;  // (on the player's shoulder: seen only from outside)
        const int cx = chunkOf(static_cast<int>(std::floor(m.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(m.z)));
        if (!renderer_.isChunkRendered(cx, cz)) continue;
        const double dx = m.x - camPos[0], dz = m.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        if (const double dy = m.y - camPos[1], reach = entityReach((static_cast<double>(m.width) * 2.0 + static_cast<double>(m.height)) / 3.0); dx * dx + dy * dy + dz * dz > reach * reach) continue;
        {  // EntityRenderer.shouldRender: its box grown by 0.5 must be in the view (the camera-relative frustum)
            const double px = m.xo + (m.x - m.xo) * partialTick_ - camPos[0], py = m.yo + (m.y - m.yo) * partialTick_ - camPos[1], pz = m.zo + (m.z - m.zo) * partialTick_ - camPos[2];
            const double half = m.width * 0.5 + (m.mirror ? 3.5 : 0.5);  // (an illusioner's images stand up to three blocks off)
            if (!frustum.mayContain({static_cast<float>(px - half), static_cast<float>(py - 0.5), static_cast<float>(pz - half)},
                                    {static_cast<float>(px + half), static_cast<float>(py + m.height + 0.5), static_cast<float>(pz + half)})) {
                continue;
            }
        }
        MobPose pose;
        pose.position = {m.xo + (m.x - m.xo) * partialTick_, m.yo + (m.y - m.yo) * partialTick_, m.zo + (m.z - m.zo) * partialTick_};
        // (the drawn body eases after the way it moves; the head keeps its aim: its turn is against the drawn body)
        const float yawNow = m.yawo + wrap(m.yaw - m.yawo) * partial;
        pose.bodyYaw = std::isnan(m.bodyYaw) ? yawNow : m.bodyYawO + wrap(m.bodyYaw - m.bodyYawO) * partial;
        pose.headYaw = std::clamp(wrap(yawNow + m.headYaw - pose.bodyYaw), -85.0f, 85.0f);
        pose.headPitch = m.headPitch;
        pose.walkPosition = m.limbPos - m.limbSpeed * (1.0f - partial);
        pose.walkSpeed = std::min(1.0f, m.limbSpeedO + (m.limbSpeed - m.limbSpeedO) * partial);
        pose.ageTicks = static_cast<double>(m.age) + partialTick_;
        pose.sizeScale = m.size > 0 ? static_cast<float>(m.size) : m.phantomSize > 0 ? 1.0f + 0.15f * static_cast<float>(m.phantomSize) : m.growth < 0 ? 0.5f : 1.0f;
        pose.baby = m.growth < 0 && m.size <= 0;
        pose.sheared = m.sheared;
        pose.woolColor = m.color;
        if (m.customName == "Dinnerbone" || m.customName == "Grumm") pose.upsideDown = m.height;
        if (m.customName == "jeb_") pose.rainbow = static_cast<float>(std::fmod(pose.ageTicks, 400.0)) + static_cast<float>(m.id % 16) * 25.0f;
        pose.casting = m.casting > 0;
        // The weapon as it is used, and the picture of it (items/bow.json, crossbow.json: a bow 20 ticks to full, a crossbow 25).
        std::string drawnWeapon;
        const std::string_view who = m.species->id;
        const bool hunting = m.target != 0 || m.targetMob != 0;
        if (m.mainHand == "bow" && (m.species->traits & kMobArcher) != 0) {  // (SkeletonRenderer.getArmPose, Illusioner.getArmPose)
            if (hunting) pose.aim = MobPose::Aim::Bow;
            if (m.drawTicks >= 0) drawnWeapon = m.drawTicks < 13 ? "item/bow_pulling_0" : m.drawTicks < 18 ? "item/bow_pulling_1" : "item/bow_pulling_2";
        } else if (m.mainHand == "crossbow" && (who == "pillager" || who == "piglin")) {  // (Pillager.getArmPose, Piglin.getArmPose)
            const bool loaded = m.drawTicks >= 1000, winding = m.drawTicks >= 0 && !loaded;
            if (winding) pose.aim = MobPose::Aim::CrossbowCharge, pose.crossbowTicks = static_cast<float>(m.drawTicks) + partial;
            else if (loaded || who == "pillager") pose.aim = MobPose::Aim::CrossbowHold;
            if (loaded) drawnWeapon = "item/crossbow_arrow";
            else if (winding) drawnWeapon = m.drawTicks < 15 ? "item/crossbow_pulling_0" : "item/crossbow_pulling_1";
        } else if (hunting && (who == "skeleton" || who == "stray" || who == "bogged" || who == "parched" || who == "wither_skeleton")) {
            pose.aim = MobPose::Aim::Blade;
        }
        pose.swing = m.armSwing > 0 ? (static_cast<float>(6 - m.armSwing) + partial) / 6.0f : 0.0f;
        pose.glowing = m.effects.level("glowing") >= 0;
        pose.outlineOnly = pose.glowing && m.effects.level("invisibility") >= 0;
        pose.dancing = m.dancing;
        pose.holding = !m.mainHand.empty();
        pose.peek = m.peekO + (m.peek - m.peekO) * static_cast<float>(partialTick_);
        pose.attachFace = m.attach;
        pose.spikes = m.spikesO + (m.spikes - m.spikesO) * static_cast<float>(partialTick_);
        pose.tail = m.tailO + (m.tail - m.tailO) * static_cast<float>(partialTick_);
        if (std::string_view(m.species->id) == "guardian" || std::string_view(m.species->id) == "elder_guardian") {  // (the eye looks at the player)
            const double gy = m.y + m.height * 0.5, py = player_.eyeY();
            pose.eyeY = py - gy > 0.0 ? 0.0f : 1.0f;
            const double yr = static_cast<double>(m.yaw + m.headYaw) * 3.14159265358979 / 180.0;  // (the head against the body)
            const double vx = -std::sin(yr), vz = std::cos(yr);
            double tx = m.x - player_.x, ty = gy - py, tz = m.z - player_.z;
            const double tl = std::max(1.0e-6, std::sqrt(tx * tx + ty * ty + tz * tz));
            tx /= tl, tz /= tl;
            const double rx = tz, rz = -tx;  // (Vec3.yRot(pi / 2))
            const double dot = vx * rx + vz * rz;
            pose.eyeX = static_cast<float>(std::sqrt(std::abs(dot)) * 2.0 * (dot > 0.0 ? 1.0 : dot < 0.0 ? -1.0 : 0.0));
        }
        if (m.species->traits & kMobFangs) pose.fangs = m.fangWarmup >= 0 ? 0.0f : m.fangLife >= 20 ? 1.0f : 1.0f - (static_cast<float>(20 - m.fangLife) + static_cast<float>(partialTick_)) / 20.0f;
        pose.armor = m.armor;
        for (std::size_t g = 0; g < 4; ++g) {
            const std::string& parts = gearComponentsOf(m, g);
            const auto item = parts.empty() ? std::nullopt : itemRegistry().find(m.armor[g]);
            if (!item) continue;
            ItemStack worn(*item, 1);
            worn.components = parts;
            pose.armorFoil[g] = hasFoil(worn);
            pose.armorTrim[g] = armorTrim(worn);
            pose.armorTint[g] = worn.tintColor;
        }
        pose.standFlags = m.showArms ? 4 : 0;  // (an armor stand's arms: the model keeps them only with the flag)
        pose.sitting = m.sitting;
        const auto between = [partial](float o, float n) { return o + (n - o) * static_cast<float>(partial); };
        pose.lie = between(m.lieO, m.lie), pose.lieTail = between(m.lieTailO, m.lieTail), pose.relax = between(m.relaxO, m.relax);
        pose.poppy = m.poppy;
        pose.riding = m.vehicle != 0;
        // WardenModel: the keyframed emerge (6.68 s) and dig (5 s) animations, from the tick each began (its model sinks and rises itself).
        if (m.emerging > 0) pose.animation = &kWardenEmerge, pose.animationSeconds = static_cast<float>((134 - m.emerging + partialTick_) / 20.0);
        else if (m.digging > 0) pose.animation = &kWardenDig, pose.animationSeconds = static_cast<float>((100 - m.digging + partialTick_) / 20.0);
        else if (m.roaring > 0 && std::string_view(m.species->id) == "warden") pose.animation = &kWardenRoar, pose.animationSeconds = static_cast<float>((84 - m.roaring + partialTick_) / 20.0);
        else if (m.booming > 0) pose.animation = &kWardenSonicBoom, pose.animationSeconds = static_cast<float>((60 - m.booming + partialTick_) / 20.0);
        else if (m.sniffing > 0) pose.animation = &kWardenSniff, pose.animationSeconds = static_cast<float>((83 - m.sniffing + partialTick_) / 20.0);
        else if (m.swinging > 0) pose.animation = &kWardenAttack, pose.animationSeconds = static_cast<float>((7 - m.swinging + partialTick_) / 20.0);
        pose.stand = m.standAnimO + (m.standAnim - m.standAnimO) * static_cast<float>(partialTick_);
        {  // the animals' own poses and pictures (ArmadilloModel, SnifferModel, FrogModel, GoatModel, FoxRenderer, PandaRenderer, AxolotlRenderer)
            const std::string_view k = m.species->id;
            const float walkPos = pose.walkPosition * 0.05f, walkSpeed = pose.walkSpeed;  // (KeyframeAnimation.applyWalk: seconds per unit of walk, how much)
            const auto walk = [&](const KeyframeAnimation& a, float timeMul, float speedMul) {
                pose.walkAnimation = &a;
                pose.walkSeconds = walkPos * timeMul;
                pose.walkScale = std::min(1.0f, walkSpeed * speedMul);
            };
            if (k == "armadillo") {
                pose.inShell = (m.rolled > 0 && m.shellTicks >= 5) || (m.rolled < 0 && m.rolled < -4);
                if (m.rolled > 0 && m.shellTicks < 10) pose.animation = &kArmadilloRollUp, pose.animationSeconds = static_cast<float>((m.shellTicks + partialTick_) / 20.0);
                else if (m.rolled > 0 && m.peekTime > 0) pose.animation = &kArmadilloPeek, pose.animationSeconds = static_cast<float>((50 - m.peekTime + partialTick_) / 20.0);
                else if (m.rolled < 0) pose.animation = &kArmadilloRollOut, pose.animationSeconds = static_cast<float>((30 + m.rolled + partialTick_) / 20.0);
                else if (m.rolled == 0) walk(kArmadilloWalk, 16.5f, 2.5f);
            } else if (k == "sniffer") {
                if (m.digTicks > 0) pose.animation = &kSnifferDig, pose.animationSeconds = static_cast<float>((160 - m.digTicks + partialTick_) / 20.0);
                walk(kSnifferWalk, 9.0f, 100.0f);
            } else if (k == "frog") {
                if (m.tongue > 0) pose.animation2 = &kFrogTongue, pose.animation2Seconds = static_cast<float>((10 - m.tongue + partialTick_) / 20.0);
                if (m.inWater) walk(kFrogSwim, 1.0f, 2.5f);
                else walk(kFrogWalk, 1.5f, 2.5f);
            } else if (k == "happy_ghast") {
                if (!m.body.isEmpty()) pose.body = m.body.type().name;
                for (const Mob& o : mobSim_->mobs()) pose.ropes |= o.leash == 3 && o.leashHolder == m.id;
            } else if (k == "parrot") {
                if (!m.variant.empty()) pose.texture = "parrot/parrot_" + m.variant;
                pose.parrotPose = m.shoulder != 0 ? 4 : m.dancing ? 3 : m.sitting ? 2 : !m.onGround ? 0 : 1;  // (ParrotModel.getPose)
                const float flap = m.flapO + (m.flap - m.flapO) * partial;
                pose.flap = (std::sin(flap) + 1.0f) * (m.flapSpeedO + (m.flapSpeed - m.flapSpeedO) * partial);
                if (m.shoulder != 0) {  // ParrotOnShoulderLayer: in the player's model at (+-0.4, -1.5) (-1.3 crouching), turned and walking with them
                    pose.bodyYaw = bodyYawOld_ + wrap(bodyYaw_ - bodyYawOld_) * partial;
                    pose.headYaw = wrap(player_.yaw - pose.bodyYaw);
                    pose.headPitch = player_.pitch;
                    pose.walkPosition = walkPosition_ - walkSpeed_ * (1.0f - partial);
                    pose.walkSpeed = std::min(1.0f, walkSpeedOld_ + (walkSpeed_ - walkSpeedOld_) * partial);
                    pose.ageTicks = playerAgeTicks_ + partialTick_;
                    pose.sizeScale = 0.9375f;
                    const double yaw = static_cast<double>(pose.bodyYaw) * 3.14159265358979 / 180.0, side = m.shoulder == 1 ? 0.375 : -0.375;
                    const auto feet = player_.position(partialTick_);
                    pose.position = {feet[0] + std::cos(yaw) * side, feet[1] + (player_.sneaking ? 1.21875 - 0.125 : 1.40625), feet[2] + std::sin(yaw) * side};
                }
            } else if (k == "strider" && m.cold) {  // (StriderRenderer: the cold picture, and it shakes: LivingEntityRenderer.isShaking)
                pose.texture = "strider/strider_cold";
                pose.bodyYaw += static_cast<float>(std::cos(pose.ageTicks * 3.25) * 3.14159265358979 * 0.4);
            } else if (k == "goat") {
                pose.horns = m.horns;
                if (m.ramStage == 2) pose.headPitch = 30.0f;  // (Goat.getRammingXHead: lowerHeadTick / 20 of 30 degrees)
                else if (m.ramStage == 1 && m.flyTimer > 0) pose.headPitch = std::min(20.0f, static_cast<float>(m.flyTimer) + partial) / 20.0f * 30.0f;
            } else if (k == "fox") {
                pose.crouch = m.crouch;
                pose.pouncing = m.pouncing;
                pose.foxSleeping = m.foxSleeping;
                pose.texture = std::string(m.variant == "snow" ? "fox/fox_snow" : "fox/fox") + (m.foxSleeping ? "_sleep" : "");
            } else if (k == "panda") {
                const std::string gene = pandaGene(m);
                pose.texture = gene == "normal" ? std::string("panda/panda") : "panda/panda_" + gene;
                pose.scared = gene == "worried" && dimension_ == 0 && weather_.thunder(1.0) > 0.9f && !m.inWater;
                pose.sit = m.sitTicks > 0 || pose.scared ? 1.0f : 0.0f;
                pose.eating = m.sitTicks > 0 && !m.mainHand.empty();
                pose.lieOnBack = m.lieOnBack ? 1.0f : 0.0f;
                pose.roll = m.rollTicks > 0 ? static_cast<float>(m.rollTicks) + partial : 0.0f;
                pose.unhappy = m.unhappy > 0;
                pose.sneeze = m.sneezeTicks;
            } else if (k == "axolotl" && (m.variant == "lucy" || m.variant == "wild" || m.variant == "gold" || m.variant == "cyan" || m.variant == "blue")) {
                pose.texture = "axolotl/axolotl_" + m.variant;
            }
        }
        if (const std::string kind = m.species->id; kind == "pig" || kind == "cow" || kind == "chicken" || kind == "wolf" || kind == "cat" || kind == "frog") {  // (the variant's pictures)
            for (const MobVariant& v : mobVariants(kind)) {
                if (v.name != m.variant) continue;
                pose.texture = kind == "wolf" && m.tamed && !v.tame.empty() ? v.tame : kind == "wolf" && m.angry > 0 && !v.angry.empty() ? v.angry : v.wild;
            }
        }
        if (m.tamed && std::string_view(m.species->id) == "wolf") {
            if (pose.texture.empty()) pose.texture = "wolf/wolf_tame";
            pose.collar = "wolf/wolf_collar";
            if (!m.body.isEmpty() && m.growth >= 0) pose.body = m.body.type().name, pose.bodyTint = m.body.tintColor, pose.bodyCrack = wolfArmorCrack(m.body);
        }
        if (m.tamed && std::string_view(m.species->id) == "cat") pose.collar = "cat/cat_collar";
        pose.collarColor = m.collar;
        {  // (what poseMob goes by)
            const std::string_view k = m.species->id;
            const float left = m.health / m.topHealth();
            pose.motion = &m.motion;
            if (m.boat) {  // AbstractBoat.getRowingTime: an eighth of a half turn a tick
                for (std::size_t i = 0; i < 2; ++i) pose.rowing[i] = m.boat->strokes[i] > 0 ? (static_cast<float>(m.boat->strokes[i] - 1) + static_cast<float>(partialTick_)) * 0.3926991f : 0.0f;
            }
            pose.partial = partial;
            pose.id = m.id;
            pose.onGround = m.onGround, pose.inWater = m.inWater;
            pose.moving = (m.x - m.xo) * (m.x - m.xo) + (m.z - m.zo) * (m.z - m.zo) > 1.0e-7;
            pose.angry = k == "enderman" || k == "creaking" ? m.target != 0 || m.angry > 0 : m.angry > 0;
            pose.resting = m.resting;
            pose.stung = m.stung, pose.hasEgg = m.hasEgg, pose.laying = m.layTicks > 0;
            pose.dashCooldown = std::max(0.0f, static_cast<float>(m.dashCooldown) - partial);
            pose.tailAngle = m.angry > 0 ? 1.5393804f : m.tamed ? (0.55f - (1.0f - left) * 0.4f) * 3.14159265f : 0.62831855f;  // (Wolf.getTailAngle)
            if (k == "vex" && m.swooping) pose.charging = true, pose.texture = "illager/vex_charging";
            if (k == "phantom") pose.headPitch = static_cast<float>(std::atan2(m.vy, std::sqrt(m.vx * m.vx + m.vz * m.vz)) * 180.0 / 3.14159265358979);
            if (k == "ravager") pose.stunned = m.stunned > 0 ? static_cast<float>(m.stunned) - partial : 0.0f, pose.roar = m.roaring > 0 ? static_cast<float>(m.roaring) - partial : 0.0f;
            if (k == "ravager" || k == "hoglin" || k == "zoglin") pose.attack = std::max(0.0f, static_cast<float>(m.attackCooldown - 10) - partial);
            if (k == "creaking") {
                pose.attack = std::max(0.0f, static_cast<float>(m.attackCooldown - 5) - partial);
                pose.frozen = m.burst == 1;
                pose.angry = m.burst == 1 || m.swooping;
                if (m.hurtTime > 2) pose.twitch = static_cast<float>(10 - m.hurtTime) + partial;
            }
            if (k == "warden") pose.tendrils = std::clamp((static_cast<float>(m.listenCooldown - 30) - partial) / 10.0f, 0.0f, 1.0f);
            if (k == "enderman") pose.holding = !m.carried.isEmpty();
            if (k == "copper_golem") {
                pose.holding = !m.carried.isEmpty();
                pose.atChest = m.transportAt > 0 ? static_cast<float>(m.transportAt) + partial : 0.0f;
            }
            if (k == "wither") {
                for (std::size_t i = 0; i < 2; ++i) pose.sideYaw[i] = wrap(m.sideYaw[i] - pose.bodyYaw), pose.sidePitch[i] = m.sidePitch[i];
            }
        }
        pose.saddle = m.saddled;
        if (const std::string_view k = m.species->id; (k == "nautilus" || k == "zombie_nautilus") && !m.body.isEmpty()) pose.body = m.body.type().name;
        if (horseFamily(m.species->id)) {  // the coat (HorseRenderer / LlamaRenderer), the markings, the body item and the chest
            static const char* const kCoats[7] = {"white", "creamy", "chestnut", "brown", "black", "gray", "darkbrown"};
            static const char* const kMarks[5] = {"", "white", "whitefield", "whitedots", "blackdots"};
            static const char* const kLlamas[4] = {"creamy", "white", "brown", "gray"};
            const std::string_view kind = m.species->id;
            if (kind == "horse") {
                pose.texture = std::string("horse/horse_") + kCoats[std::clamp(m.coat & 0xFF, 0, 6)];
                if (const int marks = std::clamp(m.coat >> 8, 0, 4); marks > 0) pose.overlay = std::string("horse/horse_markings_") + kMarks[marks];
            } else if (isLlama(kind)) {
                pose.texture = std::string("llama/llama_") + kLlamas[std::clamp(m.coat, 0, 3)];
            }
            if (!m.body.isEmpty() && m.growth >= 0) pose.body = m.body.type().name, pose.bodyTint = m.body.tintColor;
            else if (kind == "trader_llama") pose.body = "trader_llama_carpet";  // (LlamaDecorLayer: equipment/llama_body/trader_llama when it wears no carpet)
            pose.chested = m.chested;
        }
        if (m.bossInvul > 0) pose.texture = "wither/wither_invulnerable";
        if (m.dead() && std::string_view(m.species->id) == "ender_dragon") pose.texture = "enderdragon/dragon_exploding";  // (the dissolving picture while it dies)
        if (std::string_view(m.species->id) == "ender_dragon") {  // the neck and tail bend after the flight curve
            pose.dragonPhase = m.burst == 3 ? 0 : m.burst == 7 ? 3 : m.burst;  // (the model tells only sitting, landing itself and taking off)
            pose.dragonHist = m.hist.data();
            pose.dragonAge = m.age;
            pose.dragonEggDist = std::sqrt((m.x - 0.5) * (m.x - 0.5) + (m.y - exitPortalY_) * (m.y - exitPortalY_) + (m.z - 0.5) * (m.z - 0.5));
        }
        if (std::string_view(m.species->id) == "copper_golem" && m.weather > 0) {  // (CopperGolemOxidationLevels' pictures)
            static const char* const kStages[3] = {"_exposed", "_weathered", "_oxidized"};
            pose.texture = std::string("copper_golem/copper_golem") + kStages[std::min(m.weather, 3) - 1];
        }
        if (std::string_view(m.species->id) == "mooshroom" && m.variant == "brown") pose.texture = "cow/mooshroom_brown";
        if (std::string_view(m.species->id) == "wither" && m.health <= m.species->health / 2.0f) pose.swirl = "wither/wither_armor";  // (WitherBoss.isPowered)
        if (m.charged) pose.swirl = "creeper/creeper_armor";
        pose.swirlTime = static_cast<float>(m.age) + partial;
        if (std::string_view(m.species->id) == "iron_golem") {  // IronGolemCrackinessLayer, and IronGolem.attackAnimationTick (the 10 ticks after a blow: its cooldown above 10)
            const float left = m.health / m.species->health;
            if (left < 0.75f) pose.overlay = std::string("iron_golem/iron_golem_crackiness_") + (left < 0.25f ? "high" : left < 0.5f ? "medium" : "low");
            pose.attack = std::max(0.0f, static_cast<float>(m.attackCooldown - 10) - partial);
            pose.offerFlower = m.offerFlower;
        }
        if (const std::string_view k = m.species->id; k == "villager" || k == "zombie_villager") {  // VillagerProfessionLayer: the biome's kind, the job, its level
            const std::string base(k);
            pose.layers.push_back(base + "/type/" + m.variant);
            if (m.growth >= 0 && !m.profession.empty()) {
                pose.layers.push_back(base + "/profession/" + m.profession);
                static const char* const kBadges[5] = {"stone", "iron", "gold", "emerald", "diamond"};
                if (m.profession != "nitwit") pose.layers.push_back(base + "/profession_level/" + kBadges[std::clamp(m.villagerLevel, 1, 5) - 1]);
            }
            if (m.conversion > 0) pose.bodyYaw += static_cast<float>(std::cos(pose.ageTicks * 3.25) * 3.14159265358979 * 0.4);  // (ZombieVillagerRenderer.isShaking)
            if (m.sleeping && m.home) {  // lying in its bed, its head on the pillow (shifted toward the foot by its eye height less 0.1)
                const std::string_view facing = registry_->get(renderer_.level().block((*m.home)[0], (*m.home)[1], (*m.home)[2]), "facing");
                const int sx = facing == "east" ? 1 : facing == "west" ? -1 : 0, sz = facing == "south" ? 1 : facing == "north" ? -1 : 0;
                pose.sleepYaw = facing == "south" ? 90.0f : facing == "north" ? 270.0f : facing == "east" ? 180.0f : 0.0f;
                const double shift = static_cast<double>(m.growth < 0 ? m.species->young.eye : m.species->grown.eye) - 0.1;
                pose.position[0] -= sx * shift;
                pose.position[2] -= sz * shift;
            }
        }
        // LivingEntityRenderer / AbstractZombieRenderer / SkeletonRenderer.isShaking: frozen through, or turning into another kind (a zombie under
        // water, or any of them in powder snow)
        if (const std::string_view k = m.species->id; m.chill >= kFrozenFully || (m.wet >= 600 && (k == "zombie" || k == "husk" || k == "frostbite" || k == "zombie_villager")))
            pose.bodyYaw += static_cast<float>(std::cos(pose.ageTicks * 3.25) * 3.14159265358979 * 0.4);
        pose.hurt = m.hurtTime > 0 || m.dead() ? (static_cast<float>(m.hurtTime) - partial) / 10.0f : 0.0f;
        if (m.dead()) pose.hurt = 1.0f;
        pose.death = m.dead() ? static_cast<float>(m.deathTime) + partial + 1.0f : 0.0f;
        pose.swell = m.fuse > 0 ? (static_cast<float>(m.fuse) + (m.fuseDir > 0 ? partial : -partial)) / 28.0f : 0.0f;
        int sky = 15, block = 0;
        renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 1.0)), static_cast<int>(std::floor(pose.position[2])), sky, block);
        pose.light = entityLightColor(sky, shinesInTheDark(m.species->id) ? 15 : block, static_cast<float>(services_.options.gamma));
        if (m.burn > 0) mobs_->renderFlame(viewProj, camPos, pose.position, m.width, m.height, playerAgeTicks_ + partialTick_);  // (Entity.displayFireAnimation)
        pose.bodyHidden = m.effects.level("invisibility") >= 0;  // (LivingEntityRenderer: an invisible one leaves out its body model and the layers that copy it, not its armour)
        if (const std::string_view k = m.species->id; k == "chest_minecart" || k == "hopper_minecart" || k == "tnt_minecart" || k == "furnace_minecart") {
            if (hidden) continue;  // (an invisible cart is not drawn at all)  // the cart and its block (display offsets 8, 1, 6)
            mobs_->render(viewProj, camPos, m.species->id, pose);
            if (k == "furnace_minecart") {  // (MinecartFurnace.getDefaultDisplayBlockState: a furnace facing north, lit while it has fuel)
                if (const auto furnace = registry_->find("furnace")) {
                    const Block shown = registry_->with(registry_->with(*furnace, "facing", "north"), "lit", m.cartFuel > 0 ? "true" : "false");
                    hand_.renderCartBlock(renderer_, viewProj, camPos, shown, pose.position, pose.bodyYaw, pose.headPitch, 6, -1.0, sky, block);
                }
                continue;
            }
            if (const auto shown = registry_->find(k.substr(0, k.size() - 9)))
                hand_.renderCartBlock(renderer_, viewProj, camPos, *shown, pose.position, pose.bodyYaw, pose.headPitch, k[0] == 'c' ? 8 : k[0] == 'h' ? 1 : 6,
                                      m.cartFuse >= 0 ? static_cast<double>(m.cartFuse) - partialTick_ : -1.0, sky, block);
            continue;
        }
        if (m.species->id == std::string_view("tropical_fish") && !m.variant.empty()) {  // TropicalFishRenderer: the small or large model in the base dye, its pattern in the other
            const long long v = std::atoll(m.variant.c_str());
            const bool large = (v & 0xFF) == 1;
            pose.tint = static_cast<int>(v >> 16 & 0xFF);
            pose.patternTint = static_cast<int>(v >> 24 & 0xFF);
            pose.pattern = std::string(large ? "fish/tropical_b_pattern_" : "fish/tropical_a_pattern_") + std::to_string(std::clamp(static_cast<int>(v >> 8 & 0xFF), 0, 5) + 1);
            mobs_->render(viewProj, camPos, large ? "tropical_fish_large" : "tropical_fish", pose);
            continue;
        }
        if (m.species->id == std::string_view("sulfur_cube")) {  // SulfurCubeRenderer: the block it holds, or its core, in the see-through shell
            if (!m.body.isEmpty() && m.body.type().blockIndex >= 0) {
                const double fuse = m.cartFuse >= 0 ? static_cast<double>(m.cartFuse) - static_cast<double>(partialTick_) : -1.0;
                if (fuse >= 0.0 && fuse < 10.0) pose.sizeScale *= static_cast<float>(1.0 + 0.3 * std::pow(1.0 - fuse / 10.0, 4.0));  // (TntRenderer.getSwellAmount)
                if (!pose.bodyHidden) hand_.renderCubeBlock(renderer_, viewProj, camPos, registry_->defaultState(m.body.type().blockIndex), pose.position, pose.bodyYaw, static_cast<double>(pose.sizeScale) * 0.5, fuse, sky, block);
                pose.bodyHidden = true;
                pose.motion = nullptr;  // (ponytail: it does not flatten as it lands, or its block would show through the shell)
            }
            mobs_->render(viewProj, camPos, m.size == 1 ? "sulfur_cube_small" : "sulfur_cube", pose);
            continue;
        }
        if (m.species->id == std::string_view("pufferfish") && m.puff < 2) {  // (PufferfishRenderer: the small and the medium model)
            mobs_->render(viewProj, camPos, m.puff == 0 ? "pufferfish_small" : "pufferfish_medium", pose);
            continue;
        }
        if (m.mirror && !m.dead() && m.effects.level("invisibility") >= 0) {  // IllusionerRenderer: nothing where it is, but its four images, each swaying a little
            const auto at = pose.position;
            const auto held = itemRegistry().find(m.mainHand);
            pose.bodyHidden = pose.outlineOnly = false;
            for (std::size_t i = 0; i < 4; ++i) {
                const auto off = m.mirror->offset(i, partial);
                const double sway = static_cast<double>(i);
                pose.position = {at[0] + off[0] + std::cos(sway + pose.ageTicks * 0.5) * 0.025, at[1] + off[1] + std::cos(sway + pose.ageTicks * 0.75) * 0.0125,
                                 at[2] + off[2] + std::cos(sway + pose.ageTicks * 0.7) * 0.025};
                BodyHands hands;
                mobs_->render(viewProj, camPos, m.species->id, pose, &hands);
                if (held && hands.valid) hand_.renderItemInHand(renderer_, viewProj, ItemStack(*held, 1), hands.right, false, sky, block, drawnWeapon);
            }
            continue;
        }
        const ItemStack onHead = gearStack(m, 0);
        const bool wearsBlock = !onHead.isEmpty() && onHead.type().armorSlot == EquipSlot::None;
        if ((m.mainHand.empty() && m.offHand.empty() && !wearsBlock) || m.dead()) {
            mobs_->render(viewProj, camPos, m.variant == "warm" && m.growth >= 0 && std::string_view(m.species->id) == "zombie_nautilus" ? "zombie_nautilus_coral" : m.species->id, pose);
            if (pose.holding && std::string_view(m.species->id) == "enderman" && !hidden && !m.dead() && m.carried.type().blockIndex >= 0) {  // (an enderman's block)
                hand_.renderCarriedBlock(renderer_, viewProj, camPos, registry_->defaultState(m.carried.type().blockIndex), pose.position, pose.bodyYaw, sky, block);
            }
            continue;
        }
        BodyHands hands;
        mobs_->render(viewProj, camPos, m.species->id, pose, &hands);
        if (const auto item = itemRegistry().find(m.mainHand); item && hands.valid) {
            const ItemStack held(*item, 1);
            const ItemDials::At at{m.x, m.z, m.yaw};  // (a compass in its hand points from where it stands)
            hand_.renderItemInHand(renderer_, viewProj, held, hands.right, false, sky, block, drawnWeapon.empty() ? itemIcons_.dials.model(held, &at, m.id) : drawnWeapon);
        }
        if (const ItemStack second = gearStack(m, 5); !second.isEmpty() && hands.valid) hand_.renderItemInHand(renderer_, viewProj, second, hands.left, true, sky, block);
        if (const auto item = itemRegistry().find(m.mainHand); item && !hands.valid && hands.hasHead && std::string_view(m.species->id) == "fox")
            hand_.renderInMouth(renderer_, viewProj, ItemStack(*item, 1), hands.head, m.foxSleeping, m.growth < 0, sky, block);
        if (const auto item = itemRegistry().find(m.mainHand); item && hands.hasHead && std::string_view(m.species->id) == "panda" && pose.sit > 0.0f && !pose.scared) {
            // PandaHoldsItemLayer: at (0.1, -0.6, 1.4) in the model's space while it sits; eating, it moves up and back with its paws
            const double s = std::sin(pose.ageTicks * 0.6), y = pose.eating ? -0.6 - (0.2 * s + 0.2) : -0.6, z = pose.eating ? 1.4 - 0.09 * s : 1.4;
            hand_.renderGroundAt(renderer_, viewProj, ItemStack(*item, 1), hands.head, 0.1, y, z, sky, block);
        }
        if (wearsBlock) drawWornHead(onHead, hands, sky, block);
    }
    std::vector<ItemEntity> fireballs;  // (a fireball is drawn as the item of the fire charge, a sprite: the game has a model of its own)
    for (const Projectile& p : mobSim_->projectiles()) {
        const int cx = chunkOf(static_cast<int>(std::floor(p.x)));
        const int cz = chunkOf(static_cast<int>(std::floor(p.z)));
        if (!renderer_.isChunkRendered(cx, cz)) continue;
        const double dx = p.x - camPos[0], dz = p.z - camPos[2];
        if (dx * dx + dz * dz > maxDistSq) continue;
        if (p.kind == Projectile::Kind::Arrow) {
            MobPose pose;
            pose.position = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
            pose.bodyYaw = p.yawO + wrap(p.yaw - p.yawO) * static_cast<float>(partialTick_);
            pose.headPitch = p.pitchO + (p.pitch - p.pitchO) * static_cast<float>(partialTick_);
            int sky = 15, block = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1])), static_cast<int>(std::floor(pose.position[2])), sky, block);
            pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
            mobs_->render(viewProj, camPos, !p.item.isEmpty() ? "thrown_trident" : p.spectral ? "spectral_arrow" : "arrow", pose);
        } else if (p.kind == Projectile::Kind::WitherSkull) {  // WitherSkullRenderer: the skull, blue when it is a dangerous one
            MobPose pose;
            pose.position = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_, p.zo + (p.z - p.zo) * partialTick_};
            pose.bodyYaw = static_cast<float>(std::atan2(p.vx, p.vz) * 180.0 / 3.14159265358979);
            pose.headPitch = static_cast<float>(std::atan2(p.vy, std::sqrt(p.vx * p.vx + p.vz * p.vz)) * 180.0 / 3.14159265358979);
            if (p.crit) pose.texture = "wither/wither_invulnerable";
            pose.light = entityLightColor(15, 15, static_cast<float>(services_.options.gamma));
            mobs_->render(viewProj, camPos, "wither_skull", pose);  // (a stuck one points the way it flew)
        } else if (p.kind == Projectile::Kind::LlamaSpit) {  // LlamaSpitRenderer: seven small cubes along its flight
            MobPose pose;
            pose.position = {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_ + 0.15, p.zo + (p.z - p.zo) * partialTick_};
            pose.bodyYaw = static_cast<float>(std::atan2(p.vx, p.vz) * 180.0 / 3.14159265358979);
            pose.headPitch = static_cast<float>(std::atan2(p.vy, std::sqrt(p.vx * p.vx + p.vz * p.vz)) * 180.0 / 3.14159265358979);
            int sky = 15, block = 0;
            renderer_.lightAtWithCarried(static_cast<int>(std::floor(p.x)), static_cast<int>(std::floor(p.y)), static_cast<int>(std::floor(p.z)), sky, block);
            pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
            mobs_->render(viewProj, camPos, "llama_spit", pose);
        } else {
            const auto charge = itemRegistry().find(p.kind == Projectile::Kind::DragonFireball ? "dragon_breath" : p.kind == Projectile::Kind::WindCharge ? "wind_charge" : p.kind == Projectile::Kind::WitherSkull ? "wither_skeleton_skull" : p.kind == Projectile::Kind::ShulkerBullet ? "shulker_shell" : p.kind == Projectile::Kind::Snowball ? "snowball" : p.kind == Projectile::Kind::IceBall ? "ice_ball" : p.kind == Projectile::Kind::Egg ? "egg" : p.kind == Projectile::Kind::EnderPearl ? "ender_pearl" : p.kind == Projectile::Kind::XpBottle ? "experience_bottle" : p.kind == Projectile::Kind::EyeOfEnder ? "ender_eye" : p.kind != Projectile::Kind::Potion ? "fire_charge" : p.lingering ? "lingering_potion" : "splash_potion");
            if (!charge) continue;
            ItemEntity e;
            e.stack = ItemStack(*charge, 1);
            e.x = p.x;
            e.y = p.y;
            e.z = p.z;
            e.xo = p.xo;
            e.yo = p.yo;
            e.thrownScale = p.kind == Projectile::Kind::LargeFireball ? 3.0f : p.kind == Projectile::Kind::SmallFireball ? 0.75f : 1.0f;
            e.zo = p.zo;
            e.age = p.age;
            e.pickupDelay = ItemEntity::kNeverPickUp;
            fireballs.push_back(std::move(e));
        }
    }
    if (!fireballs.empty()) hand_.renderGroundItems(renderer_, viewProj, camPos, fireballs, partialTick_);
}

// The End portal and gateway blocks near the player, looked for twice a second: only a section whose palette has one is read.
void GameSession::findEndPortals() {
    const auto now = std::chrono::steady_clock::now();
    if (now - endPortalsAt_ < std::chrono::milliseconds(500)) return;
    endPortalsAt_ = now;
    endPortals_.clear();
    const std::optional<Block> portal = registry_->find("end_portal"), gateway = registry_->find("end_gateway");
    if (!portal || !gateway) return;
    const int px = chunkOf(static_cast<int>(std::floor(player_.x))), pz = chunkOf(static_cast<int>(std::floor(player_.z)));
    for (const auto& [pos, chunk] : renderer_.level().chunks()) {
        if (!chunk || std::abs(pos.x - px) > 6 || std::abs(pos.z - pz) > 6) continue;
        eachBlockIn(pos.x, pos.z, [&](Block b) { return b == *portal || b == *gateway; },
                    [&](int x, int y, int z, Block b) { endPortals_.push_back({{x, y, z}, b == *gateway}); });
    }
}

// In 3D (the 3DS): how near the nearest thing in view is, up to a block, for where the two eyes' pictures meet (stereo.hpp).
// ponytail: 15 rays over the picture and the mobs' boxes; a thin post between two rays, or a boat, is not seen until it is in the way of one.
void GameSession::measureNearest(const Camera& cam) {
    const double now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(), seconds = std::clamp(now - std::exchange(nearestAt_, now), 0.0, 1.0);
    if (frustumMargin <= 0.0f || !ready_) return;
    const auto f = cam.look.forward();
    const double yaw = static_cast<double>(cam.look.yaw) * 0.017453292519943295;
    const std::array<double, 3> right = {-std::cos(yaw), 0.0, -std::sin(yaw)};
    const std::array<double, 3> up = {right[1] * f[2] - right[2] * f[1], right[2] * f[0] - right[0] * f[2], right[0] * f[1] - right[1] * f[0]};
    const double tall = std::tan(static_cast<double>(cam.fov) * 0.5 * 0.017453292519943295), wide = tall * static_cast<double>(lastAspect_);
    const std::array<double, 3> eye = {cam.x, cam.y, cam.z};
    double nearest = kNearestMost;
    for (int row = -1; row <= 1; ++row) {
        for (int column = -2; column <= 2; ++column) {
            std::array<double, 3> way{};
            for (std::size_t a = 0; a < 3; ++a) way[a] = f[a] + right[a] * wide * column * 0.475 + up[a] * tall * row * 0.95;
            const double length = std::sqrt(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]);
            for (double& a : way) a /= length;
            if (const auto hit = raycastBlocks(renderer_.level(), eye, way, nearest * length)) nearest = std::min(nearest, hit->distance / length);
        }
    }
    if (mobSim_) {
        for (const Mob& m : mobSim_->mobs()) {
            if (m.id == mount_ || std::abs(m.x - eye[0]) > 4.0 || std::abs(m.z - eye[2]) > 4.0 || std::abs(m.y - eye[1]) > 6.0) continue;
            const double half = static_cast<double>(m.width) * 0.5;
            const std::array<double, 3> to = {std::clamp(eye[0], m.x - half, m.x + half) - eye[0], std::clamp(eye[1], m.y, m.y + static_cast<double>(m.height)) - eye[1],
                                              std::clamp(eye[2], m.z - half, m.z + half) - eye[2]};
            const double ahead = to[0] * f[0] + to[1] * f[1] + to[2] * f[2], aside = std::abs(to[0] * right[0] + to[2] * right[2]);
            if (ahead > 0.0 && aside <= ahead * wide) nearest = std::min(nearest, ahead);
        }
    }
    stereo.nearest = nearestLater(stereo.nearest, static_cast<float>(nearest), static_cast<float>(seconds));
}

void GameSession::moveSecondCamera() {
    if (!joined_) return;
    const Seated second(*this, 1);
    (void)renderer_.setSecondCamera(camera());
}

void GameSession::renderWorld(int framebufferWidth, int framebufferHeight) {
    const Seated first(*this, 0);
    if (!ready_ || !joined_) return renderView(camera(), framebufferWidth, framebufferHeight);
    struct Whole {  // (the whole screen again, whatever is thrown in between)
        WorldRenderer& renderer;
        int width, height;
        ~Whole() {
            renderer.setView(0);
            gl::Disable(gl::SCISSOR_TEST);
            gl::Viewport(0, 0, width, height);
        }
    } whole{renderer_, framebufferWidth, framebufferHeight};
    const int h = framebufferHeight / 2;
    for (int view = 0; view < 2; ++view) {
        const int y = view == 1 ? 0 : h;  // (from the bottom)
        gl::Viewport(0, y, framebufferWidth, h);
        gl::Enable(gl::SCISSOR_TEST);
        gl::Scissor(0, y, framebufferWidth, h);
        renderer_.setView(view);
        const Seated player(*this, view);
        renderView(camera(), framebufferWidth, h);
    }
}

void GameSession::drawOwnBody(const std::array<double, 3>& camPos) {
    BodyPose pose = selfPose();
    int sky = 15, block = 0;
    renderer_.lightAtWithCarried(static_cast<int>(std::floor(pose.position[0])), static_cast<int>(std::floor(pose.position[1] + 1.0)), static_cast<int>(std::floor(pose.position[2])), sky, block);
    pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
    BodyHands hands;
    body_->render(renderer_.viewProjection(), camPos, pose, &hands);
    if (burnTicks_ > 0 && mobs_ && info_.gameType != 3) {  // (the player's flames, seen from outside)
        const Aabb box = player_.boundingBox();
        mobs_->renderFlame(renderer_.viewProjection(), camPos, pose.position, static_cast<float>(box.maxX - box.minX), static_cast<float>(box.maxY - box.minY), pose.ageTicks);
    }
    drawSelfItems(renderer_.viewProjection(), hands, sky, block);
}

void GameSession::renderView(const Camera& cam, int framebufferWidth, int framebufferHeight) {
    const FramePart part(FramePart::kModels);
    SlowSteps steps;
    const auto drew = [](const char* what) { if (gpuPart != nullptr) gpuPart(what); };
    {  // What the compasses and clocks drawn this frame point at (the HUD and the menus after the world use it too)
        ItemDials::World& w = itemIcons_.dials.world;
        w.gameTime = gameTime_, w.dimension = remote_ ? remoteDimension_ : dimension_, w.x = player_.x, w.z = player_.z, w.yaw = player_.yaw;
        w.spawnX = worldSpawn()[0], w.spawnZ = worldSpawn()[2], w.dayTime = dayTime_;
        w.lastDeath = lastDeath_, w.lastDeathDimension = lastDeathDimension_;
    }
    if (framebufferWidth > 0 && framebufferHeight > 0) lastAspect_ = static_cast<float>(framebufferWidth) / static_cast<float>(framebufferHeight);
    measureNearest(cam);
    // A torch (or any light-giving block) in the hand lights the blocks round the player while it is held.
    // (the main hand or the offhand: either one lights the way)
    const int carried = ready_ && info_.gameType != 3 && services_.options.dynamicLights ? std::max(carriedLightLevel(inventory_.selectedItem()), carriedLightLevel(inventory_.offhand())) : 0;
    renderer_.setCarriedLight(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)), carried);
    // Under water the sky is gone and the world fades into the biome's water fog (see water_fog.hpp).
    const bool eyesInWater = ready_ && player_.isUnderWater();
    if (eyesInWater) {
        const std::string_view biome = biomes() != nullptr ? biomeNameAt(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)))
                                                  : std::string_view();
        const WaterFog& fog = waterFogs_.forBiome(biome);
        const float vision = waterVision(waterVisionTicks_, true);
        renderer_.setUnderwater(true, underwaterFogColor(fog.color, vision), kWaterFogStart, underwaterFogEnd(fog.endFactor, vision));
    } else if (const StatusEffect* blind = ready_ ? effects_.find("blindness") : nullptr) {  // BlindnessFogFunction: black fog closing in to 5 blocks (opening up in its last second)
        const float far = static_cast<float>(renderDistance()) * 16.0f, t = blind->duration < 0 ? 1.0f : std::min(1.0f, static_cast<float>(blind->duration) / 20.0f);
        const float end = far + (5.0f - far) * t;
        renderer_.setUnderwater(true, {0.0f, 0.0f, 0.0f}, end * 0.25f, end);
    } else if (const StatusEffect* dark = ready_ ? effects_.find("darkness") : nullptr) {  // DarknessFogFunction: black fog to 15 blocks, fading with the effect's
        // blend (its last 22 ticks), and LightTexture.calculateDarknessScale: the light map darkened by up to 0.45 in a slow pulse (cos of
        // 0.025 pi a tick), the Brightness option taken away by the blend.
        const float far = static_cast<float>(renderDistance()) * 16.0f, b = dark->duration < 0 ? 1.0f : std::clamp(static_cast<float>(dark->duration) / 22.0f, 0.0f, 1.0f);
        const double t = static_cast<double>(gameTime_) + partialTick_;
        const float pulse = static_cast<float>(services_.options.darknessEffectScale), gamma = b * pulse;  // (the Darkness Pulsing option)
        const float scale = std::max(0.0f, static_cast<float>(std::cos(t * 3.14159265358979 * 0.025)) * 0.45f * gamma) * pulse;
        renderer_.setDarkness(scale, gamma);
        setEntityDarkness(scale, gamma);  // (held items and mobs too)
        const float end = far + (15.0f - far) * b;
        renderer_.setUnderwater(true, {0.0f, 0.0f, 0.0f}, end * 0.75f, end);
    } else {
        renderer_.setUnderwater(false);
    }
    if (!ready_ || effects_.find("darkness") == nullptr || eyesInWater || effects_.find("blindness") != nullptr) renderer_.setDarkness(0.0f, 0.0f), setEntityDarkness(0.0f, 0.0f);
    // The sky of the time of day (a tick and the part of it that has passed, while the clock runs).
    const double skyTime = static_cast<double>(dayTime_) + (timeFrozen_ || timePaused_ || !gameRuleOn("advance_time") ? 0.0 : partialTick_ * timeRate_);
    daycycle::Sky skyNow = skyDimension() != 0 ? dimensionSky(cam) : timeline_ ? timeline_->sky(skyTime) : daycycle::sky(skyTime);
    applyWeatherToSky(skyNow);
    const float dark = bossDarkO_ + (bossDark_ - bossDarkO_) * static_cast<float>(partialTick_);  // a Wither's bar: the fog and all light go dim and red
    renderer_.setBossDarkness(dark);
    setEntityBossDarkness(dark);
    for (int i = 0; i < 3; ++i) skyNow.horizon[static_cast<std::size_t>(i)] *= 1.0f - (i == 0 ? 0.3f : 0.4f) * dark;
    const bool bossFog = ready_ && dragonBarFog();  // the dragon's bar: fog from 10 to 96 blocks, and no sky behind it (FogRenderer, LevelRenderer)
    if (bossFog) skyNow.zenith = skyNow.horizon, skyNow.endSky = false;
    if (skyDimension() == 2) {  // the End's flash: its picture in the sky, and (unless Hide Lightning Flashes) it adds to the sky's light
        endFlash_.applyTo(skyNow, static_cast<float>(partialTick_));
        // (a third of it while the dragon's bar is up: LightmapRenderStateExtractor under a boss bar's world fog)
        if (!services_.options.hideLightningFlash) skyNow.skyLightFactor += dragonBarFog() ? skyNow.flash / 3.0f : skyNow.flash;
    }
    // LightmapRenderStateExtractor: night vision (or conduit power's water vision, with the eyes in water) raises the light map's ambient to
    // NightVisionColor (0x999999, 0.6) times its scale, which flickers in the effect's last 200 ticks. Held items and mobs get it too.
    const StatusEffect* nightVision = ready_ ? effects_.find("night_vision") : nullptr;
    float nightScale = 0.0f;
    if (nightVision != nullptr) nightScale = nightVisionScale(nightVision->duration, static_cast<float>(partialTick_));
    else if (eyesInWater && effects_.find("conduit_power") != nullptr) nightScale = waterVision(waterVisionTicks_, true);
    for (float& channel : skyNow.ambient) channel = std::max(channel, 0.6f * nightScale);
    renderer_.setEnvironmentFog(skyDimension() == 1 || bossFog ? 10.0f : 1.0e9f, skyDimension() == 1 || bossFog ? 96.0f : 2.0e9f);
    renderer_.setSky(skyNow);
    setEntitySkyLight(skyNow.skyLightFactor, skyNow.skyLightColor, skyNow.ambient);
    setGlintOptions(static_cast<float>(services_.options.glintSpeed), static_cast<float>(services_.options.glintStrength));
    steps.done("models: the sky's state");
    renderer_.render(cam, framebufferWidth, framebufferHeight, renderDistance());
    steps.done("models: (the blocks)");
    drew("blocks");
    if (joined_) tagView_ = renderer_.viewProjection();
    if (!ready_) renderer_.renderTranslucent();
    if (ready_ && target_) renderer_.drawSelection(cam, framebufferWidth, framebufferHeight, target_->x, target_->y, target_->z, services_.options.highContrastBlockOutline);
    if (ready_ && digPos_ && destroyStage(digProgress_) >= 0) renderer_.drawBreakOverlay(cam, framebufferWidth, framebufferHeight, (*digPos_)[0], (*digPos_)[1], (*digPos_)[2], destroyStage(digProgress_));
    for (auto it = crackedBlocks_.begin(); ready_ && it != crackedBlocks_.end();) {  // (LevelRenderer.destroyingBlocks: within 32 blocks)
        const auto& [pos, stage, until] = it->second;
        const double dx = pos[0] + 0.5 - cam.x, dy = pos[1] + 0.5 - cam.y, dz = pos[2] + 0.5 - cam.z;
        if (dx * dx + dy * dy + dz * dz <= 32.0 * 32.0) renderer_.drawBreakOverlay(cam, framebufferWidth, framebufferHeight, pos[0], pos[1], pos[2], stage);
        it = gameTime_ > until ? crackedBlocks_.erase(it) : std::next(it);
    }
    if (ready_) {
        const std::array<double, 3> camPos = {cam.x, cam.y, cam.z};
        hand_.renderGroundItems(renderer_, renderer_.viewProjection(), camPos, itemEntities_.items(), partialTick_, std::min(64.0, entityReach(0.25)));
        if (!takenItems_.empty()) {  // ItemPickupParticle: from where it lay to half way up the player, faster and faster
            std::vector<ItemEntity> flying;
            for (const TakenItem& t : takenItems_) {
                const double at = (static_cast<double>(t.age) + partialTick_) / 3.0, k = std::min(at * at, 1.0);
                ItemEntity e = t.item;
                e.xo = e.x += (player_.xo + (player_.x - player_.xo) * partialTick_ - e.x) * k;
                e.yo = e.y += (player_.yo + (player_.y - player_.yo) * partialTick_ + player_.eyeHeight() / 2.0 - e.y) * k;
                e.zo = e.z += (player_.zo + (player_.z - player_.zo) * partialTick_ - e.z) * k;
                flying.push_back(std::move(e));
            }
            hand_.renderGroundItems(renderer_, renderer_.viewProjection(), camPos, flying, partialTick_);
        }
        steps.done("models: outlines, items");
        renderRemotePlayers(camPos);
        renderLocalMobs(camPos);
        steps.done("models: mobs");
        if (!remote_) renderFrames(camPos);
        renderShelves(camPos);
        renderSpawners(camPos);
        renderShownItems(camPos);
        if (!remote_) renderPaintings(camPos);
        renderTestMobs(camPos);
        if (physics_) hand_.renderBlockEntities(renderer_, renderer_.viewProjection(), physics_->fallingBlocks(), physics_->primedTnt(), camPos, partialTick_);
        if (redstone_ || !landedBlocks_.empty()) {
            // A block a piston has put down is drawn here until the chunk's new mesh, a few frames later, has it: it blinked out in between. (A server's transient blocks too.)
            const Level& level = renderer_.level();
            if (redstone_) for (const auto& p : redstone_->takeLanded()) landedBlocks_.push_back({p, renderer_.meshAsked(p[0], p[1], p[2]), gameTime_ + 20});
            std::erase_if(landedBlocks_, [&](const LandedBlock& l) {
                const Block b = level.block(l.pos[0], l.pos[1], l.pos[2]);
                return gameTime_ > l.until || (!l.as && registry_->isAir(b)) || registry_->type(b).name == "moving_piston" || renderer_.meshShows(l.pos[0], l.pos[1], l.pos[2], l.asked);
            });
            auto draws = redstone_ ? redstone_->movingDraws(static_cast<float>(partialTick_)) : decltype(redstone_->movingDraws(0.0f)){};
            for (const LandedBlock& l : landedBlocks_) draws.push_back({l.as ? *l.as : level.block(l.pos[0], l.pos[1], l.pos[2]), {double(l.pos[0]), double(l.pos[1]), double(l.pos[2])}});
            hand_.renderMovingBlocks(renderer_, renderer_.viewProjection(), draws, camPos);
        }
        steps.done("models: frames to pistons");
        renderBlockAnims(camPos);
        steps.done("models: chests and others");
        renderShadows(cam);
        renderBanners(camPos);
        steps.done("models: shadows, banners");
        drew("models");
        renderer_.renderTranslucent();  // (the water after the entities, so what is under it is seen through it)
        steps.done("models: water");
        drew("water");
        particles_.render(renderer_, cam, partialTick_);
        steps.done("models: particles");
        if (remote_) {  // the leads a server tells of, from each held thing to its holder (the knots are entities of their own)
            // ponytail: the game's sag and its two-lead ends are not worked out here: Particles draws one plain rope
            std::vector<Particles::Rope> ropes;
            const auto at = [&](const net::RemotePlayer& p, double up) -> std::array<double, 3> {
                const std::string* type = remote_->mobName(p.type);
                float width = 0.6f, height = 1.8f;
                if (type != nullptr) (void)MobRenderer::sizeOf(*type, width, height);
                if (type != nullptr && *type == "leash_knot") height = 0.0f;
                return {p.xo + (p.x - p.xo) * partialTick_, p.yo + (p.y - p.yo) * partialTick_ + static_cast<double>(height) * up, p.zo + (p.z - p.zo) * partialTick_};
            };
            for (const auto& [id, p] : remote_->players()) {
                if (p.leashHolder == 0) continue;
                if (p.leashHolder == remote_->selfEntity()) {
                    ropes.push_back({at(p, 0.75), leadHand()});
                } else if (const auto holder = remote_->players().find(p.leashHolder); holder != remote_->players().end()) {
                    ropes.push_back({at(p, 0.75), at(holder->second, 0.6)});
                }
            }
            particles_.renderLeashes(renderer_, cam, ropes);
        }
        if (mobSim_) {  // the leads: from the mob (its leash offset, about its eyes) to the player's hand or the knot; the knots themselves
            std::vector<Particles::Rope> ropes;
            std::vector<std::array<int, 3>> knots;
            const double pt = partialTick_;
            for (const Mob& m : mobSim_->mobs()) {
                if (m.leash == 0 || m.dead()) continue;
                const std::array<double, 3> from = {m.xo + (m.x - m.xo) * pt, m.yo + (m.y - m.yo) * pt + static_cast<double>(m.height) * 0.75, m.zo + (m.z - m.zo) * pt};
                std::array<double, 3> to;
                if (m.leash == 3) {  // (held by a mob: a wandering trader's hand)
                    const Mob* h = mobSim_->find(m.leashHolder);
                    if (h == nullptr) continue;
                    to = {h->xo + (h->x - h->xo) * pt, h->yo + (h->y - h->yo) * pt + static_cast<double>(h->height) * 0.6, h->zo + (h->z - h->zo) * pt};
                } else if (m.leash == 2) {
                    to = {m.knot[0] + 0.5, m.knot[1] + 0.5, m.knot[2] + 0.5};
                    if (std::find(knots.begin(), knots.end(), m.knot) == knots.end()) knots.push_back(m.knot);
                } else {
                    to = leadHand();
                }
                ropes.push_back({from, to});
            }
            particles_.renderLeashes(renderer_, cam, ropes);
            for (const auto& k : knots) {
                MobPose pose;
                pose.position = {k[0] + 0.5, k[1] + 0.375 - 1.501, k[2] + 0.5};  // (the knot sits at y + 0.375; the mob drawing lifts models by 1.501)
                int sky = 15, block = 0;
                renderer_.lightAtWithCarried(k[0], k[1], k[2], sky, block);
                pose.light = entityLightColor(sky, block, static_cast<float>(services_.options.gamma));
                mobs_->render(renderer_.viewProjection(), {cam.x, cam.y, cam.z}, "leash_knot", pose);
            }
        }
        steps.done("models: leads");
        findEndPortals();
        particles_.renderEndPortals(renderer_, cam, endPortals_, static_cast<double>(remote_ ? remoteTicks_ : gameTime_) + partialTick_);
        particles_.renderOrbs(renderer_, cam, partialTick_, orbs_.orbs());
        if (mobSim_ && !remote_) {  // guardians staring at the player: their beams (getAttackAnimationScale: the attack time over 80, an elder's 60)
            std::vector<Particles::Beam> beams;
            const double pt = partialTick_;
            for (const Mob& m : mobSim_->mobs()) {
                const std::string_view id = m.species->id;
                if ((id != "guardian" && id != "elder_guardian") || m.dead() || m.target != 1 || m.shootCooldown <= 0) continue;
                const float charge = std::min(1.0f, (static_cast<float>(m.shootCooldown) + static_cast<float>(pt)) / (id == "elder_guardian" ? 60.0f : 80.0f));
                const double mx = m.xo + (m.x - m.xo) * pt, my = m.yo + (m.y - m.yo) * pt + static_cast<double>(m.height) * 0.5, mz = m.zo + (m.z - m.zo) * pt;
                const double px = player_.xo + (player_.x - player_.xo) * pt, py = player_.yo + (player_.y - player_.yo) * pt + 0.9, pz = player_.zo + (player_.z - player_.zo) * pt;
                beams.push_back({{mx, my, mz}, {px, py, pz}, charge, static_cast<double>(gameTime_) + pt});
            }
            for (const Mob& m : mobSim_->mobs()) {  // the end crystal healing the dragon: its beam, from the dragon to the crystal's middle
                if (m.healCrystal == 0 || m.dead()) continue;
                const Mob* c = mobSim_->find(m.healCrystal);
                if (c == nullptr || c->dead()) continue;
                const double mx = m.xo + (m.x - m.xo) * pt, my = m.yo + (m.y - m.yo) * pt, mz = m.zo + (m.z - m.zo) * pt;
                beams.push_back({{mx, my, mz}, {c->x, c->y + 1.0, c->z}, 1.0f, static_cast<double>(gameTime_) + pt, true});
            }
            for (const Mob& c : mobSim_->mobs()) {  // the dragon being brought back: the four crystals' beams, and the new pillars' to the middle
                if (c.dead() || std::string_view(c.species->id) != "end_crystal") continue;
                std::optional<std::array<double, 3>> to;
                if (c.shielded) to = std::array<double, 3>{0.0, 128.0, 0.0};
                if (dragonRespawn_ && std::find(dragonRespawn_->crystals.begin(), dragonRespawn_->crystals.end(), c.id) != dragonRespawn_->crystals.end()) to = dragonRespawn_->beam;
                if (to) beams.push_back({{(*to)[0] + 0.5, (*to)[1], (*to)[2] + 0.5}, {c.x, c.y + 1.0, c.z}, 1.0f, static_cast<double>(gameTime_) + pt, true});
            }
            particles_.renderBeams(renderer_, cam, beams);
        }
        if (!conduits_.empty()) {
            std::vector<std::array<int, 3>> windy;
            for (const auto& [pos, life] : conduits_)
                if (life.frames >= 16 && registry_->type(renderer_.level().block(pos[0], pos[1], pos[2])).name == "conduit") windy.push_back(pos);
            particles_.renderConduitWind(renderer_, cam, windy, gameTime_);
        }
        if (!beaconBeams_.empty()) {  // the beacons' beams (a beacon broken since the last look has none)
            std::vector<Particles::BeaconBeam> beams;
            for (const auto& p : beaconBeams_) {
                const auto& q = p.pos;
                if (registry_->type(renderer_.level().block(q[0], q[1], q[2])).name == "beacon") beams.push_back({q, static_cast<double>(remote_ ? remoteTicks_ : gameTime_) + partialTick_, p.segments});
            }
            particles_.renderBeaconBeams(renderer_, cam, beams);
        }
        if (!remote_ && dimension_ == 2) {
            for (const Mob& m : mobSim_ ? mobSim_->mobs() : std::vector<Mob>{})
                if (std::string_view(m.species->id) == "ender_dragon" && m.dead() && m.deathTime > 0)
                    particles_.renderDragonRays(renderer_, cam, {m.x, m.yo + (m.y - m.yo) * partialTick_ + 2.0, m.z}, std::min(1.0f, (static_cast<float>(m.deathTime) + static_cast<float>(partialTick_)) / 200.0f));
            std::vector<Particles::BeaconBeam> beams;  // TheEndGatewayRenderer: magenta to the sky over a new gateway, purple and shorter on one just used
            for (const GatewayBeam& b : gatewayBeams_) {
                const float percent = std::clamp((static_cast<float>(gameTime_ - b.start) + static_cast<float>(partialTick_)) / (b.spawning ? 200.0f : 40.0f), 0.0f, 1.0f);
                const float scale = std::sin(percent * 3.14159265f);
                const int reach = static_cast<int>(scale * (b.spawning ? 255.0f : 50.0f));
                if (reach > 0) beams.push_back({b.pos, static_cast<double>(gameTime_) + partialTick_, {{b.spawning ? 0xC74EBDu : 0x8932B8u, reach * 2}}, reach, scale});
            }
            particles_.renderBeaconBeams(renderer_, cam, beams);
        }
        std::vector<Particles::BoltDraw> bolts;
        for (const Bolt& b : bolts_) bolts.push_back({b.x, b.y, b.z, b.seed});
        steps.done("models: portals to beams");
        drew("particles");
        if (services_.options.cloudStatus != CloudStatus::Off && !eyesInWater) {
            particles_.renderClouds(renderer_, cam, partialTick_, gameTime_, services_.options.cloudStatus == CloudStatus::Fancy, services_.options.cloudRange, skyNow.cloud,
                                    skyNow.cloudHeight, skyNow.horizon);
        }
        steps.done("models: clouds");
        drew("clouds");
        particles_.renderWeather(renderer_, cam, partialTick_, weatherColumns_, skyDimension() == 0 ? weather_.rain(partialTick_) : 0.0f, gameTime_, bolts, static_cast<float>(services_.options.gamma));
        {  // the world border (BorderStatus: still, growing, shrinking)
            const std::uint32_t rgb = border_.lerpLeft <= 0 || border_.toSize == border_.fromSize ? 0x20A0FFu : border_.toSize > border_.fromSize ? 0x40FF80u : 0xFF3030u;
            const long long millis = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            particles_.renderBorder(renderer_, cam, {border_.minX(), border_.maxX(), border_.minZ(), border_.maxZ(), renderDistance() * 16.0, rgb, millis});
        }
        if (body_ && info_.gameType != 3) {
            if (perspective_ != 0) drawOwnBody(camPos);  // F5: the player seen from outside
            if (joined_) {
                const Seated other(*this, 1 - seat_);
                if (!dead_) drawOwnBody(camPos);
            }
        }
    }
    if (ready_ && hook_) {  // FishingHookRenderer: the line, 16 black pieces sagging from the rod to the hook
        const auto& h = *hook_;
        const double pt = static_cast<double>(partialTick_);
        const double hx = h.xo + (h.x - h.xo) * pt, hy = h.yo + (h.y - h.yo) * pt, hz = h.zo + (h.z - h.zo) * pt;
        const std::array<double, 3> tip = rodTip(static_cast<float>(partialTick_));
        const double dx = tip[0] - hx, dy = tip[1] - hy, dz = tip[2] - hz;
        std::vector<WorldRenderer::DebugLine> line;
        for (int i = 0; i < 16; ++i) {
            const double t0 = i / 16.0, t1 = (i + 1) / 16.0;
            line.push_back({hx + dx * t0, hy + dy * (t0 * t0 + t0) * 0.5, hz + dz * t0, hx + dx * t1, hy + dy * (t1 * t1 + t1) * 0.5, hz + dz * t1, 0.0f, 0.0f, 0.0f, 1.0f});
        }
        renderer_.drawDebugLines(cam, framebufferWidth, framebufferHeight, line);
    }
    if (mobs_ && ghostTicks_ > 0) mobs_->renderGuardianGhost(renderer_.viewProjection(), viewRotation(cam.look), 30.0f - static_cast<float>(ghostTicks_) + static_cast<float>(partialTick_));
    if (mobs_) mobs_->renderGlowOutlines(renderer_.viewProjection());  // (over everything in the world)
    if (const auto lines = ready_ ? debugGizmos() : std::vector<WorldRenderer::DebugLine>(); !lines.empty()) renderer_.drawDebugLines(cam, framebufferWidth, framebufferHeight, lines);  // (after the entities: the lines are not drawn into the depth)
    if (ready_ && perspective_ == 0 && !hudHidden_ && info_.gameType != 3 && !usingSpyglass_ && sleepTicks_ < 0) {  // (nor a sleeper)  // the hand (F1 hides it, and spectators have none; spyglass view hides hand)
        steps.done("models: weather, border");
        drew("weather");
        HandFrame frame;
        frame.width = framebufferWidth;
        frame.height = framebufferHeight;
        frame.partialTick = partialTick_;
        frame.yaw = player_.yaw;
        frame.pitch = player_.pitch;
        frame.rightHanded = services_.options.mainHandRight;
        frame.sleeve = services_.options.modelParts[frame.rightHanded ? 3 : 2];  // right_sleeve, left_sleeve
        frame.offSleeve = services_.options.modelParts[frame.rightHanded ? 2 : 3];
        frame.brightness = static_cast<float>(services_.options.gamma);
        renderer_.lightAt(static_cast<int>(std::floor(cam.x)), static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)), frame.sky, frame.block);
        frame.block = std::max(frame.block, carried);  // the hand holding the torch is lit by it
        if (cam.bobX != 0.0f || cam.bobY != 0.0f || cam.bobRollDegrees != 0.0f || cam.bobPitchDegrees != 0.0f) {
            frame.bob = bobTransform(cam.bobX, cam.bobY, cam.bobRollDegrees, cam.bobPitchDegrees);
        }
        if (shieldTicks_ >= 0) frame.blocking = shieldOffhand_ ? 2 : 1;
        if (bowTicks_ >= 0) frame.bowDrawn = static_cast<float>(bowTicks_) + static_cast<float>(partialTick_);
        frame.bowOffhand = bowOffhand_;
        if (hook_) frame.rodCast = !inventory_.selectedItem().isEmpty() && inventory_.selectedItem().type().name == "fishing_rod" ? 1 : 2;
        if (tridentTicks_ >= 0) {
            frame.tridentDrawn = static_cast<float>(tridentTicks_) + static_cast<float>(partialTick_);
            frame.tridentOffhand = tridentOffhand_;
        }
        if (crossbowTicks_ >= 0) {
            frame.crossbowDrawn = static_cast<float>(crossbowTicks_) + static_cast<float>(partialTick_);
            frame.crossbowOffhand = crossbowOffhand_;
            frame.crossbowCharge = crossbowChargeTicks(crossbowOffhand_ ? inventory_.offhand() : inventory_.selectedItem());
        }
        if (usingItem_ && useDuration_ > 0) {
            frame.useDuration = useDuration_;
            frame.useOffhand = usedSlot_ == Inventory::kOffhand;
            frame.useRemaining = static_cast<float>(useTicksLeft_) - static_cast<float>(partialTick_) + 1.0f;
        }
        BodyPose worn;
        wearOwnSkin(worn);
        const Texture2D* const skin = worn.customSkin != nullptr ? worn.customSkin : body_ ? &body_->skinTexture(worn.skin) : nullptr;
        hand_.setSkin(skin, worn.customSkin != nullptr ? worn.customSlim : worn.skin >= 0 && worn.skin < 9);
        stereo.hand = true;
        hand_.render(renderer_, frame);
        stereo.hand = false;
        steps.done("models: hand");
    }
    drew("hand");
    renderer_.endFrame();
}

// The account's own skin once it has come; until then (and with no network) the default one its id gives, as the game picks it. No account: the plain Steve.
void GameSession::wearOwnSkin(BodyPose& pose) {
    if (net::Uuid id{}; net::parseUuid(services_.playerUuid, id)) pose.skin = net::defaultSkinOf(id);
    if (const char* skin = std::getenv("FALCON_BODY_SKIN")) pose.skin = std::atoi(skin);  // (tests: one of the default skins, 0-17)
    if (const auto texture = skinTextures_.find(localSkinHash_); !localSkinHash_.empty() && texture != skinTextures_.end()) {
        pose.customSkin = texture->second.get();
        pose.customSlim = skinSlim_[localSkinHash_];
    }
}

// How the player stands and what they wear (AvatarRenderState): for F5, and for the inventory's figure.
BodyPose GameSession::selfPose() {
    const float t = static_cast<float>(partialTick_);
    const auto wrap = [](float degrees) {
        float d = std::fmod(degrees, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    BodyPose pose;
    pose.position = player_.position(partialTick_);
    pose.scale = static_cast<float>(player_.attributes.scale);
    pose.bodyYaw = bodyYawOld_ + wrap(bodyYaw_ - bodyYawOld_) * t;
    pose.headYaw = wrap(player_.yaw - pose.bodyYaw);
    pose.headPitch = player_.pitch;
    pose.walkPosition = walkPosition_ - walkSpeed_ * (1.0f - t);
    pose.walkSpeed = std::min(1.0f, walkSpeedOld_ + (walkSpeed_ - walkSpeedOld_) * t);
    pose.attackProgress = hand_.swingProgress(partialTick_);
    pose.crouching = player_.sneaking;
    if (sleepTicks_ >= 0) {  // lying in the bed (LivingEntityRenderer: turned to it, laid down, moved back to the pillow)
        pose.sleeping = true;
        pose.crouching = false;
        pose.sleepYaw = pose.bodyYaw;
        pose.headYaw = 0.0f;
        if (const auto bed = bedFacing(registry_->get(renderer_.level().block(sleepBed_[0], sleepBed_[1], sleepBed_[2]), "facing"))) {
            pose.sleepYaw = bed->bodyTurn;
            pose.hasBed = true;
            pose.bedStepX = bed->dx;
            pose.bedStepZ = bed->dz;
        }
    }
    pose.ageTicks = playerAgeTicks_ + partialTick_;
    pose.parts = services_.options.modelParts;
    if (seat_ != 0) pose.skin = 5;  // (ponytail: one of the default skins; the arm in their own view is the first player's)
    else wearOwnSkin(pose);
    pose.swimAmount = swimAmountOld_ + (swimAmount_ - swimAmountOld_) * t;
    pose.visuallySwimming = player_.isVisuallySwimming();
    if (player_.fallFlying) poseGliding(pose, static_cast<float>(player_.fallFlyTicks) + t, player_.yaw, player_.pitch, player_.vx, player_.vy, player_.vz);
    pose.cape = seat_ == 0 ? capeFor(localCapeHash_) : nullptr;
    if (pose.cape != nullptr) {
        const float flown = static_cast<float>(player_.fallFlyTicks) + t;
        const CapeAngles angles = capeAngles(cloak_, t, player_.xo, player_.x, player_.yo, player_.y, player_.zo, player_.z, bodyYawOld_, bodyYaw_, player_.fallFlying ? std::clamp(flown * flown / 100.0f, 0.0f, 1.0f) : 0.0f);
        pose.capeFlap = angles.flap;
        pose.capeLean = angles.lean;
        pose.capeLean2 = angles.lean2;
    }
    pose.elytra = !inventory_.item(Inventory::kChest).isEmpty() && inventory_.item(Inventory::kChest).type().name == "elytra";
    pose.elytraX = elytraXO_ + (elytraX_ - elytraXO_) * t;
    pose.elytraY = elytraYO_ + (elytraY_ - elytraYO_) * t;
    pose.elytraZ = elytraZO_ + (elytraZ_ - elytraZO_) * t;
    pose.inWater = player_.inWater;
    for (std::size_t i = 0; i < 4; ++i) {  // head, chest, legs, feet
        static constexpr int kSlots[4] = {Inventory::kHead, Inventory::kChest, Inventory::kLegs, Inventory::kFeet};
        const ItemStack& worn = inventory_.item(kSlots[i]);
        if (!worn.isEmpty() && worn.type().armorSlot != EquipSlot::None) pose.armor[i] = worn.type().name, pose.armorFoil[i] = hasFoil(worn), pose.armorTrim[i] = armorTrim(worn), pose.armorTint[i] = worn.tintColor;
    }
    if (usingSpyglass_) {
        if (services_.options.mainHandRight) {
            pose.rightArmPose = ArmPose::Spyglass;
            pose.leftArmPose = inventory_.offhand().isEmpty() ? ArmPose::Empty : ArmPose::Item;
        } else {
            pose.leftArmPose = ArmPose::Spyglass;
            pose.rightArmPose = inventory_.selectedItem().isEmpty() ? ArmPose::Empty : ArmPose::Item;
        }
    } else {  // AvatarRenderer.getArmPose: a loaded crossbow aimed, one charging, a shield up, a bow drawn
        const auto armPoseOf = [&](const ItemStack& stack, bool off) {
            if (stack.isEmpty()) return ArmPose::Empty;
            const std::string& name = stack.type().name;
            if (name == "crossbow" && stack.charged) return ArmPose::CrossbowHold;
            if (name == "crossbow" && crossbowTicks_ >= 0 && crossbowOffhand_ == off) return ArmPose::CrossbowCharge;
            if (name == "shield" && shieldTicks_ >= 0 && shieldOffhand_ == off) return ArmPose::Block;
            if (name == "bow" && bowTicks_ >= 0 && bowOffhand_ == off) return ArmPose::BowAndArrow;
            if (name == "trident" && tridentTicks_ >= 0 && tridentOffhand_ == off) return ArmPose::ThrowTrident;
            return ArmPose::Item;
        };
        pose.rightArmPose = armPoseOf(inventory_.selectedItem(), false);
        pose.leftArmPose = armPoseOf(inventory_.offhand(), true);
        if (!services_.options.mainHandRight) std::swap(pose.rightArmPose, pose.leftArmPose);  // (left-handed: the main hand is the left arm)
        pose.crossbowTicks = static_cast<float>(std::max(0, crossbowTicks_)) + t;
    }
    pose.leftHanded = !services_.options.mainHandRight;
    return pose;
}

// What the player's figure has in its hands and on its head.
void GameSession::drawSelfItems(const Matrix4f& viewProj, const BodyHands& hands, int sky, int block) {
    drawWornHead(inventory_.item(Inventory::kHead), hands, sky, block, &viewProj);
    if (hands.valid) {
        const bool right = services_.options.mainHandRight;
        const auto cast = [&](const ItemStack& s, bool main) {  // (items/fishing_rod.json: cast while its hook is out, in the hand that threw it)
            const bool mainRod = !inventory_.selectedItem().isEmpty() && inventory_.selectedItem().type().name == "fishing_rod";
            return hook_ && !s.isEmpty() && s.type().name == "fishing_rod" && main == mainRod ? std::string("item/fishing_rod_cast") : std::string();
        };
        hand_.renderItemInHand(renderer_, viewProj, right ? inventory_.selectedItem() : inventory_.offhand(), hands.right, false, sky, block,
                               cast(right ? inventory_.selectedItem() : inventory_.offhand(), right));
        hand_.renderItemInHand(renderer_, viewProj, right ? inventory_.offhand() : inventory_.selectedItem(), hands.left, true, sky, block,
                               cast(right ? inventory_.offhand() : inventory_.selectedItem(), !right));
    }
}

std::vector<std::string> GameSession::debugLines() const {
    const RenderStats s = renderer_.stats();
    const auto eye = player_.eye();
    std::vector<std::string> lines;
    lines.push_back(format("Firecrest " FALCON_VERSION_STRING " (game 26.4.1) - %s", info_.name.c_str()));
    lines.push_back(format("%.0f fps (%.1f ms)  cpu %.1f  gpu %.1f", fps_, frameMillis_, cpuMillis_, renderer_.gpuMillis()));
    lines.push_back("");
    const int bx = static_cast<int>(std::floor(player_.x));
    const int by = static_cast<int>(std::floor(player_.y));
    const int bz = static_cast<int>(std::floor(player_.z));
    if (services_.options.reducedDebugInfo || gameRuleOn("reduced_debug_info")) {  // "Reduced Debug Info": no position, direction or biome, only where in its chunk the player is
        lines.push_back(format("Chunk-relative: %d %d %d", bx & 15, by & 15, bz & 15));
    } else {
        lines.push_back(format("XYZ: %.3f / %.3f / %.3f", player_.x, player_.y, player_.z));
        lines.push_back(format("Block: %d %d %d   Chunk: %d %d in %d %d", bx, by, bz, bx & 15, bz & 15, chunkOf(bx), chunkOf(bz)));
        lines.push_back(format("Facing: %s (%.1f / %.1f)", facing(player_.yaw), static_cast<double>(player_.yaw), static_cast<double>(player_.pitch)));
    }
    if (biomes() != nullptr && !(services_.options.reducedDebugInfo || gameRuleOn("reduced_debug_info"))) {
        const std::string_view biome = biomeNameAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
        lines.push_back("Biome: " + std::string(biome));
    }
    lines.push_back(format("%s%s%s%s%s%s", player_.flying ? "flying " : "", player_.onGround ? "on ground " : "", player_.inWater ? "in water " : "",
                           player_.isSwimming() ? "swimming " : "", player_.sprinting ? "sprinting " : "", player_.sneaking ? "sneaking" : ""));
    lines.push_back(format("Speed: %.2f blocks/s   fall distance: %.1f", std::hypot(player_.x - player_.xo, player_.z - player_.zo) * 20.0, player_.fallDistance));
    lines.push_back("");
    lines.push_back(format("Render distance: %d  chunks: %d", renderDistance(), s.chunksLoaded));
    lines.push_back(format("Sections drawn: %d / %d", s.sectionsDrawn, s.sectionsLoaded));
    lines.push_back(format("Quads: %zu / %zu", s.quadsDrawn, s.quadsTotal));
    lines.push_back(format("Jobs waiting: %d  uploads: %d", s.jobsWaiting, s.uploadsThisFrame));
    lines.push_back(format("Water: %zu waiting (tick %lld)", fluids_.pending(), fluids_.gameTime()));
    if (mobSim_) lines.push_back(format("Mobs: %zu (%d hostile), shots: %zu", mobSim_->mobs().size(), mobSim_->count(MobKind::Hostile), mobSim_->projectiles().size()));
    lines.push_back(format("Time: %lld (day %lld), moon phase %d", dayTime_ % daycycle::kTicksPerDay, dayTime_ / daycycle::kTicksPerDay, daycycle::moonPhase(dayTime_)));
    lines.push_back(format("RAM: %.0f MB  block data %.1f MB", megabytes(processWorkingSetBytes()), megabytes(s.levelBytes)));
    lines.push_back(format("GPU: meshes %.1f MB, textures %.2f MB", megabytes(s.meshBytes), megabytes(s.textureBytes)));
    lines.push_back(format("Chunk cache: %zu chunks, %.1f MB", s.cachedChunks, megabytes(s.cacheBytes)));
    (void)eye;
    return lines;
}

// The graphics lines are read once (the OpenGL strings and the card's own memory never change); the rest is cheap.
void GameSession::refreshSystemLines() {
    if (systemMemory_.total == 0) systemMemory_ = systemMemory();
    if (!gpuLines_.empty()) return;
    const auto glString = [](gl::GLenum name) {
        const char* text = reinterpret_cast<const char*>(gl::GetString(name));
        return std::string(text != nullptr ? text : "");
    };
    const std::string vendor = glString(gl::VENDOR), renderer = glString(gl::RENDERER), version = glString(gl::VERSION);
    gpuLines_.push_back(format("Display: %dx%d (%s)", framebufferWidth_, framebufferHeight_, vendor.c_str()));
    gpuLines_.push_back(renderer);
    if (const auto adapter = findGpuAdapter(renderer); adapter && adapter->dedicatedBytes > 0) gpuLines_.push_back("Video memory: " + formatByteSize(adapter->dedicatedBytes));
    gpuLines_.push_back(version.rfind("Vulkan", 0) == 0 ? version : "OpenGL " + version);
}

// The right-hand side (the reference client's too): the program, the PC, the screen and the card, and the block looked at.
std::vector<std::string> GameSession::debugLinesRight() const {
    std::vector<std::string> lines;
    const SystemInfo& pc = systemInfo();
#if defined(__GNUC__)
    lines.push_back(format("C++20 (GCC %d.%d.%d), %d bit", __GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__, static_cast<int>(sizeof(void*) * 8)));
#elif defined(_MSC_VER)
    lines.push_back(format("C++20 (MSVC %d), %d bit", static_cast<int>(_MSC_VER), static_cast<int>(sizeof(void*) * 8)));
#else
    lines.push_back(format("C++20, %d bit", static_cast<int>(sizeof(void*) * 8)));
#endif
    if (systemMemory_.total > 0) {
        lines.push_back("System RAM: " + formatByteSize(systemMemory_.total) + " (" + formatByteSize(systemMemory_.available) + " free)");
    }
    lines.push_back("");
    if (!pc.cpu.empty()) lines.push_back(format("CPU: %dx %s", pc.logicalProcessors, pc.cpu.c_str()));
    lines.push_back("OS: " + pc.os);
    lines.push_back("");
    lines.insert(lines.end(), gpuLines_.begin(), gpuLines_.end());
    if (target_ && !(services_.options.reducedDebugInfo || gameRuleOn("reduced_debug_info"))) {
        const Block b = renderer_.level().block(target_->x, target_->y, target_->z);
        lines.push_back("");
        lines.push_back(format("Targeted Block: %d, %d, %d", target_->x, target_->y, target_->z));
        const std::string state = registry_->describe(b);  // "oak_log[axis=y]": the name, then one line a property
        const std::size_t open = state.find('[');
        lines.push_back("minecraft:" + state.substr(0, open));
        for (std::size_t at = open == std::string::npos ? state.size() : open + 1; at < state.size();) {
            std::size_t end = state.find_first_of(",]", at);
            if (end == std::string::npos) end = state.size();
            std::string property = state.substr(at, end - at);
            if (const std::size_t eq = property.find('='); eq != std::string::npos) property.replace(eq, 1, ": ");
            lines.push_back(property);
            at = end + 1;
        }
    }
    return lines;
}

// Draws the two columns, each line on its translucent strip. A right-hand line that would run into the left-hand one of its row is cut with
// "..." so the two columns never write over each other.
void GameSession::drawDebugScreen(GuiGraphics& g, int guiWidth) {
    refreshSystemLines();
    const std::vector<std::string> left = debugLines();
    std::vector<int> leftWidth(left.size(), 0);
    float y = 2.0f;
    for (std::size_t i = 0; i < left.size(); ++i, y += 10.0f) {
        if (left[i].empty()) continue;
        leftWidth[i] = g.textWidth(left[i]);
        g.fill(1, static_cast<int>(y) - 1, 2 + leftWidth[i] + 1, static_cast<int>(y) + 9, 0x90505050u);
        g.text(left[i], 2.0f, y, 0xFFE0E0E0u);
    }
    const std::vector<std::string> right = debugLinesRight();
    y = 2.0f;
    for (std::size_t i = 0; i < right.size(); ++i, y += 10.0f) {
        std::string line = right[i];
        if (line.empty()) continue;
        const int room = guiWidth - 4 - (i < leftWidth.size() && leftWidth[i] > 0 ? leftWidth[i] + 6 : 0);
        if (g.textWidth(line) > room) {
            while (line.size() > 1 && g.textWidth(line + "...") > room) line.pop_back();
            line += "...";
        }
        const int w = g.textWidth(line);
        const int x = guiWidth - 2 - w;
        g.fill(x - 1, static_cast<int>(y) - 1, x + w + 1, static_cast<int>(y) + 9, 0x90505050u);
        g.text(line, static_cast<float>(x), y, 0xFFE0E0E0u);
    }
}

void GameSession::renderLoading(GuiGraphics& g, int guiWidth, int guiHeight, float deltaTicks) {
    // LevelLoadingScreen, as the game draws it when a world opens (the "other" reason: not a portal): the panorama blurred by the
    // Menu Background Blur option with the menu tint on top; then, centred, a map of the chunks around the spawn with the text
    // above it and a 200 x 2 progress bar under the text.
    renderMenuBackground(g, services_.panorama, services_.options, guiWidth, guiHeight, deltaTicks);
    if (consoleStyle) {
        drawConsoleLoading(g, guiWidth, guiHeight, "Initializing world",
                           loadingNote.empty() ? std::string("Building terrain") : loadingNote, opening_ ? kPrepareShare + (1.0f - kPrepareShare) * smoothedProgress_ : smoothedProgress_);
        return;
    }

    constexpr int kCell = 2;            // one chunk is a 2 x 2 square
    constexpr int kMapRadius = 5 + 11 + 1;  // max(5, 3) + ChunkLevel.RADIUS_AROUND_FULL_CHUNK (11) + 1: chunks either side of the middle
    constexpr int kMapCells = kMapRadius * 2 + 1;
    constexpr int kMapSize = kMapCells * kCell;
    constexpr int kLineHeight = 9;
    constexpr int kBarWidth = 200;
    const int cx = guiWidth / 2, cy = guiHeight / 2;

    // The chunk map: the colour of each chunk's status. Where nothing has been asked for yet it is black, like an unknown status.
    // (The game's colours for EMPTY, FEATURES, LIGHT and FULL: our chunks are made, lit and drawn in that order.)
    const auto stateColor = [](ChunkLoadState state) -> std::uint32_t {
        switch (state) {
            case ChunkLoadState::Queued: return 0xFF000000u | 5526612u;       // EMPTY
            case ChunkLoadState::Generated: return 0xFF000000u | 2213376u;    // FEATURES
            case ChunkLoadState::Lit: return 0xFF000000u | 16769184u;         // LIGHT
            case ChunkLoadState::Ready: return 0xFF000000u | 16777215u;       // FULL
            case ChunkLoadState::None: break;
        }
        return 0xFF000000u;
    };
    const int centerChunkX = chunkOf(static_cast<int>(std::floor(player_.x)));
    const int centerChunkZ = chunkOf(static_cast<int>(std::floor(player_.z)));
    const int left = cx - kMapSize / 2, top = cy - kMapSize / 2;
    for (int mx = 0; mx < kMapCells; ++mx) {
        for (int mz = 0; mz < kMapCells; ++mz) {
            const ChunkLoadState state = renderer_.chunkLoadState({centerChunkX + mx - kMapRadius, centerChunkZ + mz - kMapRadius});
            const int px = left + mx * kCell, py = top + mz * kCell;
            g.fill(px, py, px + kCell, py + kCell, stateColor(state));
        }
    }

    // The text sits above the map (map radius * 2 + three lines up from the middle); the bar right under the text.
    const std::string text = loadingNote.empty() ? services_.language.get("multiplayer.downloadingTerrain") : loadingNote;
    const int textY = cy - kMapRadius * 2 - kLineHeight * 3;
    g.text(text, static_cast<float>(cx - g.textWidth(text) / 2), static_cast<float>(textY), kWhite);
    const int barX = cx - kBarWidth / 2, barY = textY + kLineHeight + 3;
    g.fill(barX, barY, barX + kBarWidth, barY + 2, 0xFF000000u);
    g.fill(barX, barY, barX + static_cast<int>(std::lround(std::clamp(smoothedProgress_, 0.0f, 1.0f) * static_cast<float>(kBarWidth))), barY + 2, 0xFF00FF00u);
}

void GameSession::refreshHints() {
    const long long tick = static_cast<long long>(playerAgeTicks_) / 2;
    if (tick == hintsTick_) return;
    hintsTick_ = tick;
    const ItemStack& held = inventory_.selectedItem();
    HintState s;
    if (target_) {
        const Block aimed = renderer_.level().block(target_->x, target_->y, target_->z);
        s.block = registry_->type(aimed).name;
        if (s.block == "sweet_berry_bush") {
            const std::string_view age = registry_->get(aimed, "age");
            s.ripe = age == "3" || (age == "2" && (held.isEmpty() || held.type().name != "bone_meal"));
        } else if (s.block.starts_with("cave_vines")) s.ripe = registry_->get(aimed, "berries") == "true";
    }
    if (!held.isEmpty()) s.item = held.type().name, s.itemPlaces = held.type().blockIndex >= 0, s.itemConsumable = canConsume(held);
    const double reach = std::min(3.0, target_ ? target_->distance : 3.0);
    const auto kindOf = [this](int id) -> std::string_view {  // (an entity of the server's)
        const auto it = remote_->players().find(id);
        if (it == remote_->players().end()) return {};
        const std::string* name = remote_->isPlayerEntity(it->second) ? nullptr : remote_->mobName(it->second.type);
        return name != nullptr ? std::string_view(*name) : std::string_view("player");
    };
    if (remote_) {
        s.mob = kindOf(entityUnderCrosshair(player_.eyePosition(partialTick_), aimLook().forward(), reach));
        if (riding()) s.riding = kindOf(remote_->vehicle());
    } else if (mobSim_) {
        if (const Mob* m = mobSim_->find(mobSim_->pick(player_.eyePosition(partialTick_), aimLook().forward(), reach)); m != nullptr && m->id != mount_)
            s.mob = m->species->id, s.mobTamed = m->tamed || m->horseTamed, s.mobSaddled = m->saddled, s.mobBaby = m->growth < 0;
        if (const Mob* m = mount_ != 0 ? mobSim_->find(mount_) : nullptr) s.riding = m->species->id;
    }
    s.flying = player_.flying, s.inWater = player_.isUnderWater() || (player_.inWater && !player_.onGround), s.canGlide = player_.canGlide(), s.gliding = player_.isFallFlying();
    s.sneaking = player_.sneaking;
    s.canMine = info_.gameType < 2;
    s.crafting = !creative() && info_.gameType != 3;
    if (!hints_.empty() && s == hintState_ && controlSettings.scheme == hintScheme_ && controlSettings.buttons == hintButtons_) return;
    hintState_ = s, hintScheme_ = controlSettings.scheme, hintButtons_ = controlSettings.buttons;
    hints_ = controlHints(hintScheme_, s);
}

void GameSession::renderToasts(GuiGraphics& g, int guiWidth, double nowMillis) {
    const int event = recipeToast_.update(nowMillis, services_.options.notificationDisplayTime);
    if (event > 0) playWorldSound("ui.toast.in", SoundSource::Master, 1.0f, 1.0f);
    if (event < 0) playWorldSound("ui.toast.out", SoundSource::Master, 1.0f, 1.0f);
    if (!advancementToast_.active() && !toastQueue_.empty()) {
        toastShown_ = std::move(toastQueue_.front());
        toastQueue_.erase(toastQueue_.begin());
        advancementToast_.add({itemRegistry().find(toastShown_.icon).value_or(Item::Air)});
        if (toastShown_.frame == "challenge") playWorldSound("ui.toast.challenge_complete", SoundSource::Master, 1.0f, 1.0f);
    }
    const int made = advancementToast_.update(nowMillis, services_.options.notificationDisplayTime);
    if (made > 0) playWorldSound("ui.toast.in", SoundSource::Master, 1.0f, 1.0f);
    if (made < 0) playWorldSound("ui.toast.out", SoundSource::Master, 1.0f, 1.0f);
    renderTutorial(g, guiWidth, (recipeToast_.active() ? 32.0f : 0.0f) + (advancementToast_.active() ? 32.0f : 0.0f), nowMillis);
    if (hudHidden_) return;  // (F1 hides the toasts too; their timing goes on)
    if (advancementToast_.active()) {
        const std::string title = !toastShown_.title.empty() ? toastShown_.title : services_.language.get(toastShown_.titleKey());
        advancementToast_.render(g, itemIcons_, services_.language.get("advancements.toast." + toastShown_.frame), title, guiWidth, true,
                                 toastShown_.frame == "challenge" ? 0xFFFF88FFu : 0xFFFFFF00u, recipeToast_.active() ? static_cast<float>(smallText == 1.0f ? RecipeToast::kHeight : RecipeToast::kSmallHeight) : 0.0f);
    }
    recipeToast_.render(g, itemIcons_, services_.language.get("recipe.toast.title"), services_.language.get("recipe.toast.description"), guiWidth);
}

void GameSession::renderHud(GuiGraphics& g, int guiWidth, int guiHeight, bool chatFocused) {
    const Seated first(*this, 0);
    if (!joined_ || !ready_) return drawHud(g, guiWidth, guiHeight, chatFocused);
    for (int half = 0; half < 2; ++half) {
        const Seated player(*this, half);
        g.beginHalf(half);
        drawHud(g, g.guiWidth(), g.guiHeight(), chatFocused && half == 0);
        g.endHalf();
    }
}

void GameSession::drawHud(GuiGraphics& g, int guiWidth, int guiHeight, bool chatFocused) {
    chatFocused = chatFocused || chatOpen;
    const bool onlyChat = consoleStyle && (chatFocused || sleeping());  // (LCE puts the rest of the HUD away while one types, and in bed)
    renderEffects(g, guiWidth);
    chatFont_ = &g.font();  // so a sent message can be word-wrapped
    if (!ready_) return;  // the loading screen (renderLoading) takes the place of the HUD until the world is ready

    g.beginWholeScreen();  // (what belongs to the picture of the world reaches the edges, whatever the screen size)
    const int screenWidth = g.screenWidth(), screenHeight = g.screenHeight();
    drawVignette(g, screenWidth, screenHeight);
    drawEyeOverlays(g, screenWidth, screenHeight);
    drawFireOverlay(g, screenWidth, screenHeight);
    drawFrost(g, screenWidth, screenHeight);
    // Hud.extractConfusionOverlay: with the distortion effects turned down, nausea shows as a green swirl instead, as much as they are down.
    if (const float f = static_cast<float>(nausea_) / 150.0f * (1.0f - static_cast<float>(services_.options.screenEffectScale)); f > 0.0f && portalOverlay(static_cast<float>(partialTick_)) <= 0.0f) {
        const float grow = 2.0f - f;
        const int w = static_cast<int>(static_cast<float>(screenWidth) * grow), h = static_cast<int>(static_cast<float>(screenHeight) * grow);
        const auto part = [f](float c) { return static_cast<std::uint32_t>(c * f * 255.0f); };
        g.blitAdded(g.textures().get("misc/nausea.png"), (screenWidth - w) / 2, (screenHeight - h) / 2, w, h, 0xFF000000u | part(0.2f) << 16 | part(0.4f) << 8 | part(0.2f));
    }
    drawPortalOverlay(g, screenWidth, screenHeight);
    // /posteffect. ponytail: a colour over the picture, which the Wii can do: invert as the game's (four fifths), creeper by its green alone; spider's blur and five eyes
    // are not drawn.
    // A spectator sees as a creeper or an enderman does the same way.
    const Mob* through = camera_ != 0 && perspective_ == 0 && mobSim_ && !remote_ ? mobSim_->find(camera_) : nullptr;
    const std::string_view eyes = through != nullptr ? std::string_view(through->species->id) : std::string_view();
    if (cmd_.postEffects.count("minecraft:creeper") != 0 || eyes == "creeper") g.fillBlended(0, 0, screenWidth, screenHeight, 0xFF1AFF1Au, false);
    if (cmd_.postEffects.count("minecraft:invert") != 0 || eyes == "enderman") g.fillBlended(0, 0, screenWidth, screenHeight, 0xFFCCCCCCu, true);
    drawTotem(g, screenWidth, screenHeight);
    drawSleepOverlay(g, screenWidth, screenHeight);
    drawSpyglassOverlay(g, screenWidth, screenHeight);
    if (!hudHidden_ && !usingSpyglass_ && !onlyChat) {
        // Crosshair: 15x15 in the middle (only in first person), or where the Wii Remote points.
        if (aimsFree()) {
            const int ax = static_cast<int>(std::floor((aimX + 1.0) * 0.5 * screenWidth)), ay = static_cast<int>(std::floor((aimY + 1.0) * 0.5 * screenHeight));
            g.blitSpriteInverted("hud/crosshair", ax - 7, ay - 7, 15, 15);
            drawAttackIndicator(g, ax, ay);
        } else if (perspective_ == 0) {
            g.blitSpriteInverted("hud/crosshair", (screenWidth - 15) / 2, (screenHeight - 15) / 2, 15, 15);
            drawAttackIndicator(g, screenWidth / 2, screenHeight / 2);
        }
        drawNameTags(g, screenWidth, screenHeight, camera());
    }
    g.endWholeScreen();
    if (consoleStyle && services_.options.controlHints && !hudHidden_ && !secondScreen.menu && !onlyChat && !joined_) {  // LCE: what the buttons do, under the hotbar
        refreshHints();
        drawConsolePrompts(g, hints_, guiWidth, guiHeight, controlSettings.scheme == ControlScheme::Classic);
        guiHeight -= kConsolePromptRow;
    }
    drawBossBar(g, guiWidth, guiHeight);
    if (consoleStyle && services_.options.showAutosaveIndicator) {  // LCE's autosave note, top right: the last five seconds counted down, then for 3 s that it saves
        const double left = !remote_ && savingEnabled_ && lastSaveTicks_ > 0.0 ? (saveEvery() - (playerAgeTicks_ - lastSaveTicks_)) / 20.0 : 1.0e9;
        if (saveNoteUntil_ < 0.0) saveNoteUntil_ = g.timeMillis() + 3000.0;
        const bool saving = g.timeMillis() < saveNoteUntil_;
        if (saving || (left > 0.0 && left <= 5.0)) {
            const std::string note = saving ? "Saving..." : "Autosave in " + std::to_string(static_cast<int>(std::ceil(left))) + "...";
            g.text(note, static_cast<float>(guiWidth - g.textWidth(note) - 6), secondScreen.there() ? static_cast<float>(cornerFoot(1)) : 6.0f, 0xFFFFFFFFu);
        }
    }

    // F1 hides the crosshair and the hotbar (the debug screen stays, which is what people take screenshots with).
    if (!hudHidden_ && !usingSpyglass_ && !onlyChat) {
        if (!showDebug_) drawCornerFigure(g);
        if (info_.gameType != 3) drawHotbar(g, guiWidth, guiHeight);  // (a spectator has no hotbar: no inventory)
        // (Hud.nextContextualInfoState: the locator bar takes the experience bar's place while there is something on it, but not just after experience came)
        if (vitals_.progress != progressSeen_) progressSeen_ = vitals_.progress, progressAt_ = playerAgeTicks_;
        const std::vector<LocatorDot> dots = jumpBarShown() || (survivalBars() && playerAgeTicks_ - progressAt_ < 100.0) ? std::vector<LocatorDot>() : locatorDots();
        locatorShown_ = !dots.empty();
        const int scale = secondScreen.there() ? kCornerScale : 1, barsWidth = guiWidth / scale, barsHeight = guiHeight / scale;
        g.pushPose();
        g.pose().scale(static_cast<float>(scale));
        if (survivalBars()) drawSurvivalBars(g, barsWidth, barsHeight);
        if (locatorShown_) drawLocatorBar(g, dots, barsWidth, barsHeight);
        if (info_.gameType != 3) drawMountBars(g, barsWidth, barsHeight);
        g.popPose();
        if (info_.gameType == 3) drawSpectatorMenu(g, guiWidth, guiHeight);
    }
    if (seat_ != 0) {  // (the rest is said once, on the first player's half)
        if (dead_) {
            const std::string says = services_.language.get("deathScreen.title"), again = services_.language.get("deathScreen.respawn") + ": " + services_.language.get("key.jump");
            g.text(says, static_cast<float>((guiWidth - g.textWidth(says)) / 2), static_cast<float>(guiHeight / 2 - 34), 0xFFFF5555u);
            g.text(again, static_cast<float>((guiWidth - g.textWidth(again)) / 2), static_cast<float>(guiHeight / 2 - 18), 0xFFFFFFFFu);
        }
        return;
    }
    if (other_ && !joined_ && secondPad.present && !hudHidden_) g.text(std::string(kSecondName) + ": press + to join", 52.0f, 6.0f, 0xFFFFFFFFu);
    drawPlayerList(g, guiWidth);

    if (showDebug_) drawDebugScreen(g, guiWidth);

    // The closed captions (Hud.extractRenderState: hidden with the rest of the HUD)
    if (!hudHidden_ || !services_.options.showSubtitles) {
        const Camera c = camera();
        SubtitleOverlay::Frame frame;
        frame.show = services_.options.showSubtitles;
        frame.position = {c.x, c.y, c.z};
        frame.forward = c.look.forward();
        frame.up = Look{c.look.yaw, c.look.pitch - 90.0f}.forward();
        frame.displayTime = services_.options.notificationDisplayTime;
        const double opacity = services_.options.backgroundForChatOnly ? 0.8 : services_.options.textBackgroundOpacity;
        frame.background = static_cast<std::uint32_t>(std::lround(std::clamp(opacity, 0.0, 1.0) * 255.0)) << 24;
        frame.width = guiWidth;
        frame.height = guiHeight;
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        subtitles_.render(g, services_.language, frame, now);
    }

    if (!hudHidden_) renderTitles(g, guiWidth, guiHeight);

    // The chat: faded on the HUD, full and scrollable when its screen is open (F1 hides it unless it is open).
    if (consoleStyle) chat_.bottomMargin = onlyChat && !sleeping() ? 4 : secondScreen.there() ? 28 : survivalBars() ? 62 : 48;
    if (!hudHidden_ || chatFocused) chat_.render(g, guiWidth, guiHeight, services_.options, chatFocused);
}

void GameSession::drawSpyglassOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (!usingSpyglass_ || perspective_ != 0 || info_.gameType == 3 || guiHeight <= 0 || guiWidth <= 0) return;

    const int scopeSize = std::min(guiWidth, guiHeight);
    const int x0 = (guiWidth - scopeSize) / 2;
    const int y0 = (guiHeight - scopeSize) / 2;
    const int x1 = x0 + scopeSize;
    const int y1 = y0 + scopeSize;

    // Solid black outer borders covering pillarboxes / letterboxes
    if (x0 > 0) {
        g.fill(0, 0, x0, guiHeight, 0xFF000000u);
        g.fill(x1, 0, guiWidth, guiHeight, 0xFF000000u);
    }
    if (y0 > 0) {
        g.fill(0, 0, guiWidth, y0, 0xFF000000u);
        g.fill(0, y1, guiWidth, guiHeight, 0xFF000000u);
    }

    static bool checked = false;
    static bool hasTexture = false;
    if (!checked) {
        checked = true;
        hasTexture = resources_.readBytes(TextureManager::locationOf("misc/spyglass_scope.png")).has_value();
    }

    if (hasTexture) {
        const Texture2D& scope = g.textures().get("misc/spyglass_scope.png");
        g.blit(scope, x0, y0, 0.0f, 0.0f, scopeSize, scopeSize, scope.width(), scope.height(), scope.width(), scope.height(), 0xFFFFFFFFu);
    } else {
        // Fallback: draw circular aperture vignette
        const double cx = static_cast<double>(guiWidth) * 0.5;
        const double cy = static_cast<double>(guiHeight) * 0.5;
        const double radius = static_cast<double>(scopeSize) * 0.5;
        const double r2 = radius * radius;
        for (int y = y0; y < y1; ++y) {
            const double dy = static_cast<double>(y) + 0.5 - cy;
            const double dy2 = dy * dy;
            if (dy2 >= r2) {
                g.fill(x0, y, x1, y + 1, 0xFF000000u);
            } else {
                const double dx = std::sqrt(r2 - dy2);
                const int left = static_cast<int>(std::round(cx - dx));
                const int right = static_cast<int>(std::round(cx + dx));
                if (left > x0) g.fill(x0, y, left, y + 1, 0xFF000000u);
                if (right < x1) g.fill(right, y, x1, y + 1, 0xFF000000u);
            }
        }
    }
}

// ScreenEffectRenderer.renderFire: while the player burns, two quads of the fire picture (block/fire_1, its frames played one a tick) stand half a block in front
// of the eyes, 0.3 below the middle and 0.24 either side, turned 10 degrees outwards, so the flames fill the lower part of the screen. They are put on the screen
// here by projecting the corners with the view's field of view; not seen in first person only when the camera is behind the player (F5).
void GameSession::drawFireOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (burnTicks_ <= 0 || perspective_ != 0 || info_.gameType == 3 || guiHeight <= 0) return;
    const Texture2D& fire = g.textures().get("block/fire_1.png");
    if (fire.width() <= 0 || fire.height() < fire.width()) return;
    const int frames = fire.height() / fire.width();
    const int frame = static_cast<int>(static_cast<long long>(playerAgeTicks_ + partialTick_)) % frames;
    const double tanHalf = std::tan(static_cast<double>(services_.options.fov) * 0.5 * 3.14159265358979 / 180.0);
    const double aspect = static_cast<double>(guiWidth) / static_cast<double>(guiHeight);
    for (int i = 0; i < 2; ++i) {
        const double side = i * 2 - 1, angle = side * 10.0 * 3.14159265358979 / 180.0;
        const auto corner = [&](double x, double y, double& sx, double& sy) {  // (x, y) of the quad, z = -0.5, then turned and moved
            const double vx = x * std::cos(angle) - 0.5 * std::sin(angle) - side * 0.24;
            const double depth = std::max(0.05, x * std::sin(angle) + 0.5 * std::cos(angle));
            sx = (vx / (depth * tanHalf * aspect) * 0.5 + 0.5) * guiWidth;
            sy = (0.5 - (y - 0.3) / (depth * tanHalf) * 0.5) * guiHeight;
        };
        double left = 0, top = 0, right = 0, bottom = 0, unused = 0;
        corner(-0.5, 0.5, left, top);
        corner(0.5, -0.5, right, bottom);
        corner(0.5, 0.5, unused, top);
        if (right <= left || bottom <= top) continue;
        g.blit(fire, static_cast<int>(left), static_cast<int>(top), 0.0f, static_cast<float>(frame * fire.width()), static_cast<int>(right - left), static_cast<int>(bottom - top),
               fire.width(), fire.width(), fire.width(), fire.height(), 0xE5FFFFFFu);
    }
}

// Hud.extractVignette: the edges of the view darken in dark places (vignette_ follows the light at the eyes, a hundredth a tick). The game
// takes the picture's brightness off what is under it; here the picture is made once into black of that opacity, which comes to the same.
void GameSession::drawVignette(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (!services_.options.vignette || vignette_ < 0.01f || usingSpyglass_) return;
    static bool made = false, there = false;
    if (!made) {
        made = true;
        const auto bytes = resources_.readBytes(TextureManager::locationOf("misc/vignette.png"));
        if (auto image = bytes ? decodePng(*bytes) : std::nullopt; image && !image->empty()) {
            for (std::size_t i = 0; i + 3 < image->rgba.size(); i += 4) {
                image->rgba[i + 3] = image->rgba[i];
                image->rgba[i] = image->rgba[i + 1] = image->rgba[i + 2] = 0;
            }
            g.textures().add("falcon/vignette", *image);
            there = true;
        }
    }
    if (!there) return;
    const Texture2D& t = g.textures().get("falcon/vignette");
    g.blit(t, 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, t.width(), t.height(), t.width(), t.height(), static_cast<std::uint32_t>(std::min(vignette_, 1.0f) * 255.0f) << 24 | 0xFFFFFFu);
}

// What covers the eyes in first person: a block they are inside (ScreenEffectRenderer.renderTex: its picture, a tenth as bright), water
// (renderWater: misc/underwater, a tenth opaque, sliding as the head turns), and a carved pumpkin on the head (Hud: misc/pumpkinblur).
void GameSession::drawEyeOverlays(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (perspective_ != 0 || info_.gameType == 3 || guiWidth <= 0 || guiHeight <= 0) return;
    const Block at = renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.eyeY())), static_cast<int>(std::floor(player_.z)));
    if (!dead_ && registry_->state(at).has(kStateFullCollision) && suffocates(registry_->type(at).name)) {
        static Block known = Block::Air;  // (the last block looked for, and its particle picture: BlockModelShaper.getParticleIcon)
        static std::string path;
        static bool has = false;
        if (known != at) known = at, path = models_.particleTexture(at) + ".png", has = path.size() > 4 && resources_.readBytes(TextureManager::locationOf(path)).has_value();
        if (has) {
            const Texture2D& t = g.textures().get(path);
            g.blit(t, 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, t.width(), t.width(), t.width(), t.height(), 0xFF1A1A1Au);
        } else {
            g.fill(0, 0, guiWidth, guiHeight, 0xFF0D0D0Du);
        }
    } else if (player_.isUnderWater()) {
        const Texture2D& t = g.textures().get("misc/underwater.png");
        const int w = guiWidth / 4 + 1, h = guiHeight / 4 + 1;
        const auto slide = [](double turn, int size) { return static_cast<int>((turn / 64.0 - std::floor(turn / 64.0)) * size); };
        const int left = slide(-static_cast<double>(player_.yaw), w), top = slide(static_cast<double>(player_.pitch), h);
        const auto grey = static_cast<std::uint32_t>(std::clamp(1.0f - vignette_, 0.1f, 1.0f) * 255.0f);
        for (int y = -top; y < guiHeight; y += h) {
            for (int x = -left; x < guiWidth; x += w) g.blit(t, x, y, 0.0f, 0.0f, w, h, t.width(), t.height(), t.width(), t.height(), 0x1A000000u | grey << 16 | grey << 8 | grey);
        }
    }
    const ItemStack& head = inventory_.item(Inventory::kHead);
    if (!usingSpyglass_ && !head.isEmpty() && head.type().name == "carved_pumpkin") {
        const Texture2D& t = g.textures().get("misc/pumpkinblur.png");
        g.blit(t, 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, t.width(), t.height(), t.width(), t.height(), 0xFFFFFFFFu);
    }
}

// Hud.extractTextureOverlay with POWDER_SNOW_OUTLINE_LOCATION: the frost creeps in from the edges of the screen as the player freezes.
void GameSession::drawFrost(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (frozenTicks_ <= 0) return;
    const Texture2D& frost = g.textures().get("misc/powder_snow_outline.png");
    if (frost.width() <= 0) return;
    const auto alpha = static_cast<std::uint32_t>(255 * std::min(frozenTicks_, kFrozenFully) / kFrozenFully);
    g.blit(frost, 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, frost.width(), frost.height(), frost.width(), frost.height(), alpha << 24 | 0xFFFFFFu);
}

// Hud.extractCrosshair: a little bar that fills as the next blow gains its strength; full, and a slow weapon with something alive to hit, a sword.
void GameSession::drawAttackIndicator(GuiGraphics& g, int x, int y) {
    if (services_.options.attackIndicator != AttackIndicator::Crosshair || info_.gameType == 3) return;
    const float strength = attackStrength(0.0f);
    x -= 8, y += 9;
    if (strength < 1.0f) {
        g.blitSpriteInverted("hud/crosshair_attack_indicator_background", x, y, 16, 4);
        g.blitSpriteInverted("hud/crosshair_attack_indicator_progress", x, y, 16, 4, static_cast<int>(strength * 17.0f));
    } else if (attackDelay() > 5.0f) {
        const double reach = std::min(3.0, target_ ? target_->distance : 3.0);
        const auto eye = player_.eyePosition(partialTick_);
        const auto look = aimLook().forward();
        bool alive = remote_ && entityUnderCrosshair(eye, look, reach) >= 0;
        if (const Mob* m = !remote_ && mobSim_ ? mobSim_->find(mobSim_->pick(eye, look, reach)) : nullptr) alive = !m->dead() && (m->species->traits & (kMobCart | kMobBoat | kMobCushion)) == 0;
        if (alive) g.blitSpriteInverted("hud/crosshair_attack_indicator_full", x, y, 16, 16);
    }
}

// LCE's Interface Opacity: the bars let the world through, but for the moment after another slot was chosen, while the item's name shows.
std::uint32_t GameSession::interfaceTint() const {
    if (!consoleStyle || secondScreen.there()) return 0xFFFFFFFFu;
    const int alpha = std::max(highlight_.alpha(), static_cast<int>(std::lround(services_.options.interfaceOpacity * 255.0)));
    return (static_cast<std::uint32_t>(std::clamp(alpha, 0, 255)) << 24) | 0xFFFFFFu;
}

// Hud.extractItemHotbar and extractSelectedItemName: the 182x22 bar at the bottom middle with the nine hotbar stacks, the selected
// slot ringed, the offhand stack in its own little frame to the left, and the fading name of the held item above.
void GameSession::drawHotbar(GuiGraphics& g, int guiWidth, int guiHeight) {
    HotbarLayout layout = computeHotbarLayout(guiWidth, guiHeight, survivalBars());  // (the name sits higher where the bars are)
    if (secondScreen.there()) layout.nameY = guiHeight - 24;
    if (!secondScreen.there()) {  // (there it is on that one: renderTouchPanel)
    const std::uint32_t tint = interfaceTint();
    g.blitSprite("hud/hotbar", layout.left, layout.top, 182, 22, tint);
    g.blitSprite("hud/hotbar_selection", layout.selectionX(inventory_.selected), layout.selectionY(), 24, 23, tint);
    if (consoleStyle) {  // (its lower edge, which the picture leaves out: there the screen ends under it, here it does not)
        const int x = layout.selectionX(inventory_.selected), y = layout.selectionY() + 23;
        g.fill(x, y, x + 24, y + 1, tint & 0xFF000000u);
    }
    const ItemStack& offhand = inventory_.offhand();
    if (!offhand.isEmpty()) {
        g.blitSprite("hud/hotbar_offhand_left", layout.offhandSpriteX, layout.offhandSpriteY, 29, 24, tint);
        drawItemStack(g, itemIcons_, offhand, layout.offhandItemX, layout.offhandItemY);
    }
    for (int slot = 0; slot < 9; ++slot) drawItemStack(g, itemIcons_, inventory_.item(slot), layout.slotX(slot), layout.slotY());
    if (const float strength = attackStrength(0.0f); services_.options.attackIndicator == AttackIndicator::Hotbar && strength < 1.0f) {  // (a sword right of the bar, filling from below)
        const int x = guiWidth / 2 + 91 + 6, y = guiHeight - 20, filled = static_cast<int>(strength * 19.0f);
        g.blitSprite("hud/hotbar_attack_indicator_background", x, y, 18, 18);
        if (filled > 0) g.blit(g.sprite("hud/hotbar_attack_indicator_progress"), x, y + 18 - filled, 0.0f, static_cast<float>(18 - filled), 18, filled, 18, 18);
    }

    }

    const int alpha = highlight_.alpha();
    if (alpha > 0) {
        const ItemStack& stack = highlight_.stack();
        // An item with a name of its own (an anvil name) shows it in italics.
        const std::string name = (stack.customName.empty() ? "" : "\xC2\xA7o") + itemDisplayName(stack, services_.language);
        const int width = g.textWidth(name);
        const int x = (guiWidth - width) / 2;
        // textWithBackdrop: the box behind the text is the background colour of the "text background" option, which only reaches the HUD when it is set to
        // "Everywhere" (by default it is for the chat alone, and the name stands on the world without a box); it fades with the name.
        if (!services_.options.backgroundForChatOnly) {
            const int background = static_cast<int>(static_cast<float>(services_.options.textBackgroundOpacity) * 255.0f);
            if (background > 0) g.fill(x - 2, layout.nameY - 2, x + width + 2, layout.nameY + Font::kLineHeight + 2, static_cast<std::uint32_t>(background * alpha / 255) << 24);
        }
        g.text(name, static_cast<float>(x), static_cast<float>(layout.nameY), (static_cast<std::uint32_t>(alpha) << 24) | (rarityColor(stack.type().rarity) & 0xFFFFFFu));
    }
}

// Hud.extractPlayerHealth (hearts and food, 9x9 sprites) and ExperienceBar (the 182x5 strip, the level in green with a black outline above it).
void GameSession::drawSurvivalBars(GuiGraphics& g, int guiWidth, int guiHeight) {
    const SurvivalLayout l = secondScreen.there() ? cornerSurvivalLayout(guiWidth, guiHeight) : computeSurvivalLayout(guiWidth, guiHeight, vitals_.maxHealth);
    const long long tick = static_cast<long long>(playerAgeTicks_);
    const bool hardcore = info_.hardcore;
    const int maxHearts = static_cast<int>(std::ceil(vitals_.maxHealth / 2.0f));
    // The hearts blink after a hit or a heal, and the hearts just lost stay white for a moment (the game's own bookkeeping in extractPlayerHealth).
    const int health = static_cast<int>(std::ceil(vitals_.health));
    const bool blink = healthBlinkTime_ > tick && ((healthBlinkTime_ - tick) / 3) % 2 == 1;
    const double now = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (health < lastHealthShown_ && invulnerableTime_ > 0) {
        lastHealthMillis_ = now;
        healthBlinkTime_ = tick + 20;
    } else if (health > lastHealthShown_ && invulnerableTime_ > 0) {
        lastHealthMillis_ = now;
        healthBlinkTime_ = tick + 10;
    }
    if (now - lastHealthMillis_ > 1000.0) {
        displayHealth_ = health;
        lastHealthMillis_ = now;
    }
    lastHealthShown_ = health;
    // Gui.HeartType: poisoned (green) and withered (black) hearts while those effects are on
    const char* heartType = effects_.level("poison") >= 0 ? "poisoned_" : effects_.level("wither") >= 0 ? "withered_" : frozenTicks_ >= kFrozenFully ? "frozen_" : "";
    const auto heartSprite = [hardcore, heartType](const char* kind, bool blinking) {
        return std::string("hud/heart/") + heartType + (hardcore ? "hardcore_" : "") + kind + (blinking ? "_blinking" : "");
    };
    // The armor bar above the hearts (Hud.extractArmor): ten icons, each two points, only while something is worn.
    if (const int armor = static_cast<int>(armorPoints()); armor > 0) {
        for (int i = 0; i < 10; ++i) {
            const int x = l.left + i * 8;
            const int k = i * 2 + 1;
            g.blitSprite(k < armor ? "hud/armor_full" : k == armor ? "hud/armor_half" : "hud/armor_empty", x, l.armorY, 9, 9);
        }
    }
    for (int heart = maxHearts - 1; heart >= 0; --heart) {
        int y = l.heartY(heart);
        if (heartsShake(vitals_.health)) y += tickJitter(tick, heart, 2);
        const int x = l.heartX(heart);
        g.blitSprite(std::string("hud/heart/container") + (hardcore ? "_hardcore" : "") + (blink ? "_blinking" : ""), x, y, 9, 9);
        if (blink && displayHealth_ > heart * 2) g.blitSprite(heartSprite(heart * 2 + 1 == displayHealth_ ? "half" : "full", true), x, y, 9, 9);
        const BarFill fill = heartFill(heart, vitals_.health);
        if (fill != BarFill::Empty) g.blitSprite(heartSprite(fill == BarFill::Full ? "full" : "half", false), x, y, 9, 9);
    }
    // The absorption hearts (yellow), after the others
    const int absorbing = static_cast<int>(std::ceil(absorption_ / 2.0f));
    for (int j = absorbing - 1; j >= 0; --j) {
        const int heart = maxHearts + j;
        const int x = l.heartX(heart), y = l.heartY(heart);
        g.blitSprite(std::string("hud/heart/container") + (hardcore ? "_hardcore" : ""), x, y, 9, 9);
        const bool half = j == absorbing - 1 && static_cast<int>(std::ceil(absorption_)) % 2 == 1;
        g.blitSprite(std::string("hud/heart/absorbing_") + (hardcore ? "hardcore_" : "") + (half ? "half" : "full"), x, y, 9, 9);
    }
    const bool hungry = effects_.level("hunger") >= 0;  // (the food bar goes green with the hunger effect)
    for (int icon = 0; icon < 10 && mountHearts() == 0; ++icon) {  // (the mount's hearts take the food bar's place)
        int y = l.rowY;
        if (foodShakes(vitals_.saturation, vitals_.food, tick)) y += tickJitter(tick, icon, 3) - 1;
        const int x = l.foodX(icon);
        g.blitSprite(hungry ? "hud/food_empty_hunger" : "hud/food_empty", x, y, 9, 9);
        const BarFill fill = foodFill(icon, vitals_.food);
        if (fill != BarFill::Empty) g.blitSprite(std::string(fill == BarFill::Full ? "hud/food_full" : "hud/food_half") + (hungry ? "_hunger" : ""), x, y, 9, 9);
    }
    // The air bubbles above the food bar (Hud.extractAirBubbles): shown under water and while the breath is coming back; a bubble that has just gone pops.
    // (FALCON_TEST_AIR=<0..300> shows that much breath whatever the player is doing: a pinned camera, --cam, has no ticks to use any up.)
    static const char* const testAir = std::getenv("FALCON_TEST_AIR");
    const int shownAir = testAir != nullptr ? std::clamp(std::atoi(testAir), -20, 300) : airSupply_;
    if (const int maxAir = 300; player_.isUnderWater() || shownAir < maxAir) {
        const int air = std::max(shownAir, 0);
        const int bubbles = std::max(static_cast<int>(std::ceil((air - 2) * 10.0 / maxAir)), 0);
        const int popping = std::max(static_cast<int>(std::ceil(air * 10.0 / maxAir)) - bubbles, 0);
        for (int i = 0; i < bubbles + popping; ++i) g.blitSprite(i < bubbles ? "hud/air" : "hud/air_bursting", l.foodX(i), l.airY, 9, 9);
    }
    // The experience strip: the sprite is 182 wide and only the filled part of it is drawn.
    if (!jumpBarShown() && !locatorShown_) g.blitSprite("hud/experience_bar_background", l.xpLeft, l.xpTop, l.xpWidth, 5, interfaceTint());
    if (const int filled = experienceFillWidth(vitals_.progress); filled > 0 && !jumpBarShown() && !locatorShown_) {
        g.pushScissor(l.xpLeft, l.xpTop, l.xpLeft + filled * l.xpWidth / 182, l.xpTop + 5);
        g.blitSprite("hud/experience_bar_progress", l.xpLeft, l.xpTop, l.xpWidth, 5, interfaceTint());
        g.popScissor();
    }
    if (vitals_.level > 0) {
        const std::string level = std::to_string(vitals_.level);
        const float x = static_cast<float>((guiWidth - g.textWidth(level)) / 2);
        const float y = static_cast<float>(l.levelBaselineY);
        for (const auto& [dx, dy] : {std::pair{1.0f, 0.0f}, std::pair{-1.0f, 0.0f}, std::pair{0.0f, 1.0f}, std::pair{0.0f, -1.0f}}) g.text(level, x + dx, y + dy, 0xFF000000u, false);
        g.text(level, x, y, 0xFF80FF20u, false);
    }
}

int GameSession::heartRows() const {
    return (static_cast<int>(std::ceil(vitals_.maxHealth / 2.0f)) + static_cast<int>(std::ceil(absorption_ / 2.0f)) + 9) / 10;
}

// (the 3DS) Where there is room under the bars at the left and in the middle.
int GameSession::underBars() const { return survivalBars() ? cornerFoot(heartRows()) : 4; }

int GameSession::mountHearts() const {
    const Mob* m = mount_ != 0 && mobSim_ && !remote_ ? mobSim_->find(mount_) : nullptr;
    if (m == nullptr || (m->species->traits & (kMobBoat | kMobCart | kMobCushion)) != 0) return 0;
    return std::min(static_cast<int>(m->topHealth() + 0.5f) / 2, 30);
}

bool GameSession::jumpBarShown() const {
    const Mob* m = mount_ != 0 && mobSim_ && !remote_ ? mobSim_->find(mount_) : nullptr;
    return m != nullptr && m->saddled && horseFamily(m->species->id) && !isLlama(m->species->id);
}

// Hud.extractVehicleHealth: the mount's hearts where the food bar is, from the right, ten a row going up; JumpableVehicleBarRenderer: the
// jump bar in the experience bar's place, filled as far as the charge.
void GameSession::drawMountBars(GuiGraphics& g, int guiWidth, int guiHeight) {
    int hearts = mountHearts();
    if (hearts > 0) {
        const Mob* m = mobSim_->find(mount_);
        const int health = static_cast<int>(std::ceil(m->health));
        const bool corner = secondScreen.there();  // (where the food is there: cornerSurvivalLayout)
        const int right = guiWidth / 2 + 91;
        int y = corner ? 8 : guiHeight - 39;
        for (int base = 0; hearts > 0; base += 20, y += corner ? 10 : -10) {
            const int row = std::min(hearts, 10);
            hearts -= row;
            for (int i = 0; i < row; ++i) {
                const int x = right - i * 8 - 9;
                g.blitSprite("hud/heart/vehicle_container", x, y, 9, 9);
                if (i * 2 + 1 + base < health) g.blitSprite("hud/heart/vehicle_full", x, y, 9, 9);
                if (i * 2 + 1 + base == health) g.blitSprite("hud/heart/vehicle_half", x, y, 9, 9);
            }
        }
    }
    if (jumpBarShown()) {
        const int x = (guiWidth - 182) / 2, y = secondScreen.there() ? 1 : guiHeight - 24 - 5;
        g.blitSprite("hud/jump_bar_background", x, y, 182, 5);
        if (const int filled = static_cast<int>(ridingJump_.scale * 183.0f); filled > 0) {
            g.pushScissor(x, y, x + std::min(filled, 182), y + 5);
            g.blitSprite("hud/jump_bar_progress", x, y, 182, 5);
            g.popScissor();
        }
    }
}

void GameSession::setTitle(const std::string& text, bool subtitle) {  // Gui.setTitle / setSubtitle
    if (subtitle) {
        subtitle_ = text;
        return;
    }
    title_ = text;
    titleTime_ = titleFadeIn_ + titleStay_ + titleFadeOut_;
}

void GameSession::setTitleTimes(int fadeIn, int stay, int fadeOut) {  // Gui.setTimes
    if (fadeIn >= 0) titleFadeIn_ = fadeIn;
    if (stay >= 0) titleStay_ = stay;
    if (fadeOut >= 0) titleFadeOut_ = fadeOut;
    if (titleTime_ > 0) titleTime_ = titleFadeIn_ + titleStay_ + titleFadeOut_;
}

void GameSession::clearTitles(bool reset) {  // Gui.clearTitles / resetTitleTimes
    title_.clear();
    subtitle_.clear();
    titleTime_ = 0;
    if (reset) titleFadeIn_ = 10, titleStay_ = 70, titleFadeOut_ = 20;
}

void GameSession::setActionBar(const std::string& text) {  // Gui.setOverlayMessage: three seconds
    actionBar_ = text;
    actionBarTime_ = 60;
}

void drawLegacy(GuiGraphics& g, const std::string& text, float x, float y, std::uint32_t alpha, bool shadow = true);
// Text with colour codes, run by run (each in its colour, bold and underline kept); `x` is its left. Returns its width.
int legacyWidth(GuiGraphics& g, const std::string& text) {
    int w = 0;
    for (const TextSpan& span : parseLegacyFormatting(text)) w += g.textWidth(span.text, span.bold);
    return w;
}
void drawLegacy(GuiGraphics& g, const std::string& text, float x, float y, std::uint32_t alpha, bool shadow) {
    for (const TextSpan& span : parseLegacyFormatting(text)) {
        g.text(span.text, x, y, alpha << 24 | (span.hasColor ? span.rgb : 0xFFFFFFu), shadow, span.underlined, span.bold);
        x += static_cast<float>(g.textWidth(span.text, span.bold));
    }
}

// Gui.renderOverlayMessage and renderTitle: the action bar above the hotbar, fading out over its last second; the title four times over in the
// middle of the screen and the subtitle twice over under it, fading in and out.
void GameSession::renderTitles(GuiGraphics& g, int guiWidth, int guiHeight) {
    // Gui.displayScoreboardSidebar: on the right edge, a third of its height below the middle; the objective's name over its rows (names on
    // the left, red scores on the right), no shadows, on Options.getBackgroundColor(0.4) and (0.3).
    if (remote_ && !serverSlots_.empty()) {  // (DisplaySlot.teamColorToSlot: the sidebar of the player's team's colour before everyone's)
        const net::TeamInfo* mine = remote_->teamOfPlayer(services_.playerName);
        auto slot = mine != nullptr && mine->color >= 0 ? serverSlots_.find(3 + mine->color) : serverSlots_.end();
        if (slot == serverSlots_.end()) slot = serverSlots_.find(1);
        scoreboard_.sidebar = slot != serverSlots_.end() ? slot->second : std::string();
    }
    if (const Objective* shown = scoreboard_.objective(remote_ ? scoreboard_.sidebar : scoreboard_.sidebarFor(services_.playerName))) {
        const std::vector<std::pair<std::string, int>> rows = scoreboard_.sidebarRows(shown->name);
        const auto background = [&](double f) { return static_cast<std::uint32_t>(std::clamp(services_.options.backgroundForChatOnly ? f : services_.options.textBackgroundOpacity, 0.0, 1.0) * 255.0) << 24; };
        const int titleWidth = legacyWidth(g, shown->displayName), spacer = g.textWidth(": ");
        int widest = titleWidth;
        const auto rowName = [&](const std::string& holder) -> std::string {  // (a score's display name, else the holder with its team's look)
            const auto it = scoreboard_.looks.find({holder, shown->name});
            if (it != scoreboard_.looks.end() && !it->second.name.empty()) return it->second.name;
            const net::TeamInfo* team = remote_ ? remote_->teamOfPlayer(holder) : nullptr;  // (most servers write their lines as a team's prefix and suffix)
            if (team == nullptr) return scoreboard_.formatName(holder);
            const std::string color = team->color >= 0 ? std::string("\xC2\xA7") + "0123456789abcdef"[team->color & 15] : std::string();
            return legacyText(team->prefix) + color + holder + "\xC2\xA7r" + color + legacyText(team->suffix);
        };
        const auto rowScore = [&](const std::string& holder, int value) { return scoreboard_.scoreText(holder, shown->name, value, std::string("\xC2\xA7" "c")); };  // (default: ChatFormatting.RED)
        for (const auto& [name, value] : rows) {
            const std::string score = rowScore(name, value);
            widest = std::max(widest, legacyWidth(g, rowName(name)) + (score.empty() ? 0 : spacer + legacyWidth(g, score)));
        }
        const int count = static_cast<int>(rows.size()), bottom = guiHeight / 2 + count * 9 / 3, left = guiWidth - widest - 3, right = guiWidth - 3 + 2, top = bottom - count * 9;
        g.fill(left - 2, top - 9 - 1, right, top - 1, background(0.4));
        g.fill(left - 2, top - 1, right, bottom, background(0.3));
        drawLegacy(g, shown->displayName, static_cast<float>(left + widest / 2 - titleWidth / 2), static_cast<float>(top - 9), 255u, false);
        for (int i = 0; i < count; ++i) {
            const float y = static_cast<float>(bottom - (count - i) * 9);
            const auto& [holder, value] = rows[static_cast<std::size_t>(i)];
            const std::string score = rowScore(holder, value);
            drawLegacy(g, rowName(holder), static_cast<float>(left), y, 255u, false);
            drawLegacy(g, score, static_cast<float>(right - legacyWidth(g, score)), y, 255u, false);
        }
    }
    const float partial = static_cast<float>(partialTick_);
    if (!actionBar_.empty() && actionBarTime_ > 0) {
        const float f = static_cast<float>(actionBarTime_) - partial;
        const int alpha = std::min(255, static_cast<int>(f * 255.0f / 20.0f));
        if (alpha > 8) {
            const int w = legacyWidth(g, actionBar_);
            drawLegacy(g, actionBar_, static_cast<float>(guiWidth / 2 - w / 2), static_cast<float>(guiHeight - 68 - 4), static_cast<std::uint32_t>(alpha));
        }
    }
    if (title_.empty() || titleTime_ <= 0) return;
    const float f = static_cast<float>(titleTime_) - partial;
    int alpha = 255;
    if (titleTime_ > titleFadeOut_ + titleStay_) alpha = static_cast<int>((static_cast<float>(titleFadeIn_ + titleStay_ + titleFadeOut_) - f) * 255.0f / static_cast<float>(std::max(1, titleFadeIn_)));
    if (titleTime_ <= titleFadeOut_) alpha = static_cast<int>(f * 255.0f / static_cast<float>(std::max(1, titleFadeOut_)));
    alpha = std::clamp(alpha, 0, 255);
    if (alpha <= 8) return;
    g.pushPose();
    g.pose().translate(static_cast<float>(guiWidth) / 2.0f, static_cast<float>(guiHeight) / 2.0f);
    g.pushPose();
    g.pose().scale(4.0f);
    drawLegacy(g, title_, static_cast<float>(-legacyWidth(g, title_) / 2), -10.0f, static_cast<std::uint32_t>(alpha));
    g.popPose();
    if (!subtitle_.empty()) {
        g.pushPose();
        g.pose().scale(2.0f);
        drawLegacy(g, subtitle_, static_cast<float>(-legacyWidth(g, subtitle_) / 2), 5.0f, static_cast<std::uint32_t>(alpha));
        g.popPose();
    }
    g.popPose();
}

}  // namespace falcon
