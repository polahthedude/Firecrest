#include "falcon/util/frame_parts.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/util/slow_part.hpp"
#include "falcon/util/log.hpp"
#include "game_session_internal.hpp"

#include "falcon/game/block_placement.hpp"
#include "falcon/world/block_outlines.hpp"
#include "falcon/game/creative_tabs.hpp"
#include "falcon/game/item_names.hpp"
#include "falcon/game/item_render.hpp"
#include "falcon/game/menu_background.hpp"
#include "falcon/platform/memory.hpp"
#include "falcon/util/text_util.hpp"
#include "falcon/world/recipes.hpp"
#include "falcon/world/water_fog.hpp"
#include "falcon/worldgen/underground.hpp"
#include "falcon/net/remote_looks.hpp"

#include "falcon/world/hazards.hpp"

#include <algorithm>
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

// GameSession: the player's body, health, sounds and what happens to the player every tick.

namespace falcon {

// Camera.tick and AbstractClientPlayer.getFieldOfViewModifier: flying is 10% wider, and the speed against the walking speed (sprinting is +30%) widens it by half of the
// difference; a drawn bow narrows it; the option scales it all, and what is shown follows it by half the distance every tick.
void GameSession::tickFovModifier() {
    float target = 1.0f;
    if (usingSpyglass_) {
        target = 0.1f;
    } else {
        if (player_.flying) target *= 1.1f;
        target *= (player_.movementSpeed() / 0.1f + 1.0f) / 2.0f;  // (the movement speed, with Speed, Slowness and a sprint, against the walking speed)
        if (bowTicks_ >= 0) {  // (a drawn bow narrows it, by 15 % after a second)
            const float drawn = std::min(static_cast<float>(bowTicks_) / 20.0f, 1.0f);
            target *= 1.0f - drawn * drawn * 0.15f;
        }
        const float scale = static_cast<float>(services_.options.fovEffectScale);
        target = 1.0f + (target - 1.0f) * scale;
    }
    fovModifierO_ = fovModifier_;
    fovModifier_ = std::clamp(fovModifier_ + (target - fovModifier_) * 0.5f, 0.1f, 1.5f);
}

void GameSession::tickPlayer(double seconds, bool steering) {
    tickAccumulator_ += std::max(seconds, 0.0) * (remote_ ? 1.0 : static_cast<double>(cmd_.tickRate) / 20.0);  // (/tick rate)
    const int due = static_cast<int>(tickAccumulator_ / kTickSeconds);
    tickAccumulator_ -= due * kTickSeconds;
    partialTick_ = std::clamp(tickAccumulator_ / kTickSeconds, 0.0, 1.0);
    if (cmd_.sprint > 0 && ready_ && !remote_) {  // /tick sprint: as many of the world's ticks as fit in a part of the frame
        const auto from = std::chrono::steady_clock::now();
        const auto spent = [&] { return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count(); };
        for (; cmd_.sprint > 0 && spent() < 0.04; --cmd_.sprint, ++cmd_.sprinted) tickWorldOnce(false);
        cmd_.sprintSeconds += spent();
        if (cmd_.sprint <= 0) endSprint();
    }
    if (due == 0) return;
    // A menu that does not stop the game (the inventory) takes the keys: no walking, no jumping, but the world goes on.
    const PlayerInput input = steering ? sampleInput() : PlayerInput{};
    if (steering && services_.options.toggleSprint && !input.forward) sprintLatched_ = false;  // stopping ends a toggled sprint
    PlayerInput input2;
    if (steering && joined_) {
        const Seated second(*this, 1);
        input2 = sampleInput();
        if (services_.options.toggleSprint && !input2.forward) sprintLatched_ = false;
    }
    // (On a server too, as the game does: held to 2, a frame longer than 100 ms walked the player in slow motion.)
    const int limit = remote_ ? kMaxTicksPerFrame : std::max(kMaxTicksPerFrame, static_cast<int>(static_cast<float>(kMaxTicksPerFrame) * cmd_.tickRate / 20.0f));
    for (int i = 0; i < std::min(due, limit); ++i) {
        const auto began = std::chrono::steady_clock::now();
        playerAgeTicks_ += 1.0;
        ++loggedTicks_;
        tickPlayerOnce(input);
        tickSecond(input2);
        if (remote_ || cmd_.worldRuns()) {
            { const SlowPart slow("tickWorldOnce"); tickWorldOnce(true); }
            if (cmd_.steps > 0) --cmd_.steps;
        } else {
            { const SlowPart slow("tickFrozen"); tickFrozen(); }
        }
        if (camera_ != 0) followCamera(input.shift);
        tickTutorial();
        const float ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - began).count();
        if (cmd_.tickMillis.size() < 100) cmd_.tickMillis.push_back(ms);
        else cmd_.tickMillis[cmd_.tickAt++ % 100] = ms;
    }
    // Entity.checkBelowWorld: 64 below the dimension's floor (0 in the Nether and the End) the void hurts whoever is there, 4 at a time through
    // any protection, in Creative too.
    if (!pinnedPose_ && player_.y < static_cast<double>(rules().minY) - 64.0) hurt(4.0f, false, true, DamageKind::Void);
}

void GameSession::tickPlayerOnce(const PlayerInput& input) {
    ++sinceAttack_;
    if (const Item held = inventory_.selectedItem().isEmpty() ? Item::Air : inventory_.selectedItem().item; held != attackItem_) {  // (Player.tick: another item in the hand)
        attackItem_ = held;
        resetAttackStrength();
    }
    bool jumpedThisTick = false;
    if (!pinnedPose_) {  // (a pinned camera, for screenshots, freezes the player; the world goes on)
        const double vx = player_.vx, vy = player_.vy, vz = player_.vz;  // (what it was going at, for a splash)
        if (mount_ != 0) {
            { const SlowPart slow("tickMount"); tickMount(input); }
        } else if (sleepTicks_ >= 0) {
            { const SlowPart slow("tickSleep"); tickSleep(input.shift); }
        } else if (riding()) {
            { const SlowPart slow("tickRiding"); tickRiding(input); }
        } else {
            if (ridingEntity_ >= 0 || boat_) leaveVehicle();
            {
                const Aimed aimed(player_, aimLook());  // (a bow, crossbow, trident or rod lets go through the Wii Remote's crosshair)
                { const SlowPart slow("tickUsingItem"); tickUsingItem(); }
                { const SlowPart slow("tickBow"); tickBow(); }
                { const SlowPart slow("tickBundle"); tickBundle(); }
                { const SlowPart slow("tickCrossbow"); tickCrossbow(); }
                { const SlowPart slow("tickTrident"); tickTrident(); }
                { const SlowPart slow("tickFishing"); tickFishing(); }
                // A spear's charge: the ticks the use is held with a spear in hand; let go, it starts again.
                spearCharge_ = useHeld_ && inventory_.selectedItem().type().name.ends_with("_spear") ? spearCharge_ + 1 : 0;
                if (spearCharge_ > 0) spearStab();
            }
            if (pearlCooldown_ > 0) --pearlCooldown_;
            if (windCooldown_ > 0) --windCooldown_;
            if (hornCooldown_ > 0) --hornCooldown_;
            // TurtleEggBlock.stepOn: walking on turtle eggs breaks one now and then (1 in 100 a tick; landing: crackTurtleEgg(3))
            if (player_.onGround && (player_.x != player_.xo || player_.z != player_.zo)) crackTurtleEgg(100);
            if (player_.onGround && !player_.sneaking && info_.gameType != 3)  // (RedStoneOreBlock.stepOn)
                lightOre(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.2)), static_cast<int>(std::floor(player_.z)));
            if (physics_ && player_.onGround && info_.gameType != 3) physics_->stepOnIce(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.2)), static_cast<int>(std::floor(player_.z)));
            // BigDripleafBlock.entityInside: standing on a leaf's top tilts it. ponytail: only the block under the middle of the feet is looked at.
            if (physics_ && player_.onGround && player_.y - std::floor(player_.y) > 0.6875) physics_->bigDripleafStepOn(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
            if (shieldCooldown_ > 0) --shieldCooldown_;
            if (shieldTicks_ >= 0) {  // (held up while the use key is held and the shield stays in that hand)
                const ItemStack& held = shieldOffhand_ ? inventory_.offhand() : inventory_.selectedItem();
                if (!useHeld_ || dead_ || held.isEmpty() || held.type().name != "shield") shieldTicks_ = -1;
                else ++shieldTicks_;
            }
            if (mobSim_ && !dead_ && info_.gameType != 3) {  // AbstractArrow.playerTouch: the player's own stuck arrows come back
                for (ItemStack trident : mobSim_->pickUpTridents(player_.x, player_.y, player_.z)) {  // (and the player's own trident)
                    if (!inventory_.add(trident)) dropFromPlayer(trident, false);
                    playWorldSound("entity.item.pickup", SoundSource::Players, 0.2f, (randomFloat() - randomFloat()) * 1.4f + 2.0f);
                }
                if (mobSim_->pickUpArrows(player_.x, player_.y, player_.z, creative(), [this](ItemStack stack) { return inventory_.add(stack); }) > 0) {
                    playWorldSound("entity.item.pickup", SoundSource::Players, 0.2f, (randomFloat() - randomFloat()) * 1.4f + 2.0f);
                }
            }
            if (!targetResets_.empty()) {
                std::erase_if(targetResets_, [this](const TargetReset& r) {
                    if (r.at > gameTime_) return false;
                    const Block b = renderer_.level().block(r.x, r.y, r.z);
                    if (registry_->type(b).name == "composter" && registry_->get(b, "level") == "7") {  // (ComposterBlock.tick: ready)
                        setBlock(r.x, r.y, r.z, registry_->with(b, "level", "8"));
                        const std::array<double, 3> at = {r.x + 0.5, r.y + 0.5, r.z + 0.5};
                        playWorldSound("block.composter.ready", SoundSource::Blocks, 1.0f, 1.0f, &at);
                    }
                    return true;
                });
            }
            player_.usingItem = usingItem_ || shieldTicks_ >= 0 || bowTicks_ >= 0 || crossbowTicks_ >= 0 || tridentTicks_ >= 0;
            player_.gliderEquipped = gliderUsable();
            player_.autoJump = services_.options.autoJump;
            const bool wasOnGround = player_.onGround;
            player_.dolphinsGrace = effects_.level("dolphins_grace") >= 0;
            player_.entityBoxes.clear();
            // Entity.canBeCollidedWith: a boat and a living shulker are solid; a grown happy ghast from above, and all round while it keeps still.
            // (A minecart is not: it is only pushed.)
            if (mobSim_ && !remote_ && info_.gameType != 3) {
                for (const Mob& m : mobSim_->mobs()) {
                    if (m.dead() || m.id == mount_ || std::abs(m.x - player_.x) > 8.0 || std::abs(m.z - player_.z) > 8.0) continue;
                    const std::string_view k = m.species->id;
                    const Aabb box = m.box();
                    if (m.boat || k == "shulker" || (k == "happy_ghast" && m.growth >= 0 && (player_.y >= box.maxY || m.stillTimeout > 0))) player_.entityBoxes.push_back(box);
                }
            }
            if (remote_ && info_.gameType != 3) {
                for (const auto& [id, p] : remote_->players()) {
                    if (id == remote_->vehicle() || std::abs(p.x - player_.x) > 8.0 || std::abs(p.z - player_.z) > 8.0 || remote_->isPlayerEntity(p)) continue;
                    const std::string* k = remote_->mobName(p.type);
                    Aabb box{};
                    if (k == nullptr || !(k->ends_with("_boat") || k->ends_with("_raft") || *k == "shulker" || *k == "happy_ghast") || !remoteBox(p, box)) continue;
                    if (*k != "happy_ghast" || (!net::remoteBaby(*k, p) && player_.y >= box.maxY)) player_.entityBoxes.push_back(box);
                }
            }
            const double fellBefore = player_.fallDistance, yBefore = player_.y;
            { const SlowPart slow("player_.tick"); player_.tick(input, renderer_.level()); }
            if (!wasOnGround && player_.onGround) {
                crackTurtleEgg(3);  // (TurtleEggBlock.fallOn)
                if (const double fell = fellBefore + std::max(0.0, yBefore - player_.y); fell > 3.0 && !player_.flying) landingBits(player_.x, player_.y, player_.z, fell);
                const int fx = static_cast<int>(std::floor(player_.x)), fy = static_cast<int>(std::floor(player_.y - 0.2)), fz = static_cast<int>(std::floor(player_.z));
                if (!input.shift && !player_.flying && !dampensVibrations(renderer_.level().block(fx, fy, fz))) vibration(player_.x, player_.y, player_.z, 2);  // (GameEvent.HIT_GROUND)
                if (!remote_ && !player_.flying && info_.gameType != 3 && isBlockNamed(renderer_.level().block(fx, fy, fz), "farmland") &&
                    tramplesFarmland(fellBefore + std::max(0.0, yBefore - player_.y), randomFloat(), 0.6f, 1.8f)) {  // FarmlandBlock.fallOn
                    setBlock(fx, fy, fz, registry_->find("dirt").value_or(Block::Air));
                    player_.y = std::max(player_.y, fy + 1.0);
                }
            }
            jumpedThisTick = input.jump && wasOnGround && !player_.onGround && player_.vy > 0.0;
            { const SlowPart slow("tickGlide"); tickGlide(); }
            if (player_.fallFlying && player_.fallFlyTicks % 10 == 9) vibration(player_.x, player_.y, player_.z, 4);  // (GameEvent.ELYTRA_GLIDE)
            sendRemoteTick(input);
        }
        { const SlowPart slow("tickFovModifier"); tickFovModifier(); }
        waterVisionTicks_ = nextWaterVisionTicks(waterVisionTicks_, player_.isUnderWater(), info_.gameType == 3);  // the eyes get used to the water
        if (ready_ && !dead_) {
            { const SlowPart slow("footsteps"); footsteps(input.shift); }
            if (player_.honeySliding && randomFloat() < 0.2f) playWorldSound("block.honey_block.slide", SoundSource::Players, 1.0f, 1.0f);
            if (const int damage = player_.takeFallDamage(); damage > 0 && survivalBars() && !remote_) fallDamage(damage);  // (on a server it says how much it hurt)
            if (player_.inWater && !wasInWater_) splash(vx, vy, vz);
            wasInWater_ = player_.inWater;
            { const SlowPart slow("tickBody"); tickBody(); }
            { const SlowPart slow("pickUpItems"); pickUpItems(); }
            if (seat_ == 0) { const SlowPart slow("tickStatistics"); tickStatistics(jumpedThisTick); }
        }
    }
    { const SlowPart slow("tickHealth"); tickHealth(); }
    if (seat_ == 0) { const SlowPart slow("tickBossDark"); tickBossDark(); }
    if (!remote_) {  // Depth Strider's water_movement_efficiency, a third a level
        player_.attributes.waterMovementEfficiency = std::min(1.0, enchantmentLevel(inventory_.item(Inventory::kFeet), "depth_strider") * 0.3333333432674408);
        // Soul Speed (boots) on a soul sand or soul soil block under the feet, and Swift Sneak (leggings) for the sneaking speed.
        const std::string& under = registry_->type(renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.500001)), static_cast<int>(std::floor(player_.z)))).name;
        const bool onSoul = !dead_ && (under == "soul_sand" || under == "soul_soil");
        // (soul_speed's tick effects: every 5 ticks on the move a soul leaves the boots, one time in three with its sound)
        if (onSoul && gameTime_ % 5 == 0 && player_.onGround && !player_.flying && enchantmentLevel(inventory_.item(Inventory::kFeet), "soul_speed") > 0) {
            const double mx = player_.x - player_.xo, mz = player_.z - player_.zo;
            if (std::hypot(mx, mz) * 20.0 >= 1.0e-5) {
                const double px = player_.x + (static_cast<double>(randomFloat()) - 0.5) * 0.6;
                const double pz = player_.z + (static_cast<double>(randomFloat()) - 0.5) * 0.6;
                (void)particles_.spawn("soul", px, player_.y + 0.1, pz, mx * -0.2, 0.1, mz * -0.2);
                if (randomFloat() < 0.35f) {
                    const float pitch = 0.6f + randomFloat() * 0.4f;
                    playWorldSound("particle.soul_escape", SoundSource::Players, 0.6f, pitch);
                }
            }
        }
        player_.attributes.movementEfficiency = std::clamp(equipment().apply(Attribute::MovementEfficiency, onSoul ? soulSpeedEfficiency(enchantmentLevel(inventory_.item(Inventory::kFeet), "soul_speed")) : 0.0), 0.0, 1.0);
        player_.attributes.sneakingSpeed = std::clamp(equipment().apply(Attribute::SneakingSpeed, sneakingSpeedFor(enchantmentLevel(inventory_.item(Inventory::kLegs), "swift_sneak"))), 0.0, 1.0);
    }
    // Frost Walker (boots): standing on the ground and not riding, the still water in reach of the boots freezes to frosted ice, one block under the feet.
    if (ready_ && !remote_ && !dead_ && player_.onGround && mount_ == 0) {
        if (const int level = enchantmentLevel(inventory_.item(Inventory::kFeet), "frost_walker"); level > 0) {
            const auto ice = registry_->find("frosted_ice");
            const int y = static_cast<int>(std::floor(player_.y)) - 1;
            for (const auto& [x, z] : frostWalkerCells(player_.x, player_.z, level)) {
                const Block b = renderer_.level().block(x, y, z);
                if (!ice || registry_->type(b).name != "water" || registry_->state(b).fluidLevel != 0) continue;
                // ReplaceDisk predicate: air above the water, then Level.isUnobstructed for the frosted ice cell (touching does not count).
                if (registry_->type(renderer_.level().block(x, y + 1, z)).name != "air") continue;
                const Aabb cell = {static_cast<double>(x), static_cast<double>(y), static_cast<double>(z), x + 1.0, y + 1.0, z + 1.0};
                if (inPlayers(cell) || (mobSim_ && mobSim_->occupied(cell)) || (physics_ && physics_->occupied(cell))) continue;
                setBlock(x, y, z, *ice);
            }
        }
    }
    { const SlowPart slow("tickAir"); tickAir(); }
    { const SlowPart slow("tickBurning"); tickBurning(); }
    { const SlowPart slow("tickHazards"); tickHazards(); }
    if (totemTicks_ > 0) --totemTicks_;
    if (totemTicks_ > kTotemTicks - 30) particles_.hitBurst("totem_of_undying", player_.x, player_.y + 0.9, player_.z, 0.6, 1.8, 16);  // (TrackingEmitter: sixteen a tick for thirty ticks)
}

// Minecraft.tick with the game frozen: the player goes on (and its effects), the rest stands where it is.
void GameSession::tickFrozen() {
    if (!ready_) return;
    if (!dead_) { const SlowPart slow("tickEffects"); tickEffects(); }
    { const SlowPart slow("tickPortal"); tickPortal(); }
    if (mobSim_) mobSim_->standStill();
    for (ItemEntity& e : itemEntities_.items()) e.xo = e.x, e.yo = e.y, e.zo = e.z;
    { const SlowPart slow("particles_.tick"); particles_.tick(renderer_, player_.x, player_.y, player_.z); }
}

// Spectating a mob: the eyes are where its are, until it is gone or the player sneaks.
void GameSession::followCamera(bool leave) {
    if (remote_) {
        const net::RemotePlayer* e = remote_->entity(camera_);
        if (e == nullptr || info_.gameType != 3) return;  // (the server says when it is over)
        float w = 0.6f, h = 1.8f;
        if (const std::string* kind = remote_->isPlayerEntity(*e) ? nullptr : remote_->mobName(e->type)) (void)MobRenderer::sizeOf(*kind, w, h);
        const double up = h * 0.9 - (player_.eyeY() - player_.y);
        player_.xo = e->xo, player_.yo = e->yo + up, player_.zo = e->zo;
        player_.x = e->x, player_.y = e->y + up, player_.z = e->z;
        player_.vx = player_.vy = player_.vz = 0.0;
        player_.yaw = e->headYaw, player_.pitch = std::clamp(e->pitch, -90.0f, 90.0f);
        return;
    }
    const Mob* m = mobSim_ ? mobSim_->find(camera_) : nullptr;
    if (leave || m == nullptr || m->dead() || info_.gameType != 3) {
        camera_ = 0;
        return;
    }
    const double up = (m->eyeY() - m->y) - (player_.eyeY() - player_.y);
    player_.xo = m->xo, player_.yo = m->yo + up, player_.zo = m->zo;
    player_.x = m->x, player_.y = m->y + up, player_.z = m->z;
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.yaw = m->yaw + m->headYaw, player_.pitch = std::clamp(m->headPitch, -90.0f, 90.0f);
}

void GameSession::tickWorldOnce(bool withPlayer) {
    if (ready_ && !remote_ && sculkEars_ && !itemEntities_.landed) {  // (GameEvent.HIT_GROUND; ItemEntity.dampensVibrations: wool is silent)
        itemEntities_.landed = [this](const ItemEntity& e) {
            const auto wool = registry_->find(e.stack.type().name);
            const Block on = renderer_.level().block(static_cast<int>(std::floor(e.x)), static_cast<int>(std::floor(e.y - 0.2)), static_cast<int>(std::floor(e.z)));
            if (!(wool && dampensVibrations(*wool)) && !dampensVibrations(on)) vibration(e.x, e.y, e.z, 2, 35, e.thrower == -1);
        };
    }
    // (MinecraftServer.tickChildren: the functions before anything in the world moves. Vein miners look for the item with Age:0s that a block dropped.)
    if (ready_ && !remote_) { const SlowPart slow("tickCommands"); tickCommands(); }
    if (ready_ && !remote_) itemEntities_.tick(renderer_.level(), [this](int cx, int cz) { return renderer_.isChunkRendered(cx, cz); });  // (on a server the items are the server's: pumpRemote puts them there)
    if (ready_ && !remote_) {
        const auto feet = info_.gameType == 3 || dead_ ? std::nullopt : std::optional<std::array<double, 3>>({player_.x, player_.y, player_.z});
        std::optional<std::array<double, 3>> other;
        if (const Player* p = otherPlayer(); p != nullptr && info_.gameType != 3 && !otherDead()) other = {p->x, p->y, p->z};
        orbs_.tick(renderer_.level(), feet, player_.eyeHeight() / 2.0, [this](int cx, int cz) { return renderer_.isChunkRendered(cx, cz); }, other);
    }
    if (ready_) { const SlowPart slow("tickTime"); tickTime(); }
    if (bonusChestPending_ && ready_ && dimension_ == 0) placeBonusChest();
    if (ready_) { const SlowPart slow("tickWeather"); tickWeather(); }
    if (ready_) { const SlowPart slow("tickBorder"); tickBorder(); }
    if (ready_) { const SlowPart slow("tickWeatherEffects"); tickWeatherEffects(); }
    if (ready_ && !dead_ && withPlayer) { const SlowPart slow("tickAmbience"); tickAmbience(); }
    if (ready_ && !dead_ && withPlayer) { const SlowPart slow("tickEffects"); tickEffects(); }
    if (ready_ && !remote_) { const SlowPart slow("fillGeneratedLoot"); fillGeneratedLoot(mapsAside()); }
    if (ready_ && !remote_) { const SlowPart slow("tickVillagers"); tickVillagers(); }
    if (ready_ && !remote_) { const SlowPart slow("tickMobs"); tickMobs(); }
    if (ready_ && remote_) { const SlowPart slow("tickSpawners"); tickSpawners(), tickJukeboxes(), tickFollowingSounds(), tickServerVaults(); }
    if (ghostTicks_ > 0) --ghostTicks_;
    if (!remote_) pumpHeadSkins();
    if (mount_ != 0 && !pinnedPose_) { const SlowPart slow("positionRider"); positionRider(); }  // (the mount has moved: now the rider)
    if (joined_) {
        const Seated second(*this, 1);
        if (mount_ != 0) positionRider();
    }
    if (ready_) { const SlowPart slow("tickPortal"); tickPortal(); }  // (on a server only its test commands)
    { const SlowPart slow("tickAnchorRespawn"); tickAnchorRespawn(); }
    if (ready_ && !remote_ && dimension_ == 2) { const SlowPart slow("tickEndGateway"); tickEndGateway(); }
    if (ready_ && !remote_) { const SlowPart slow("tickTravellers"); tickTravellers(); }
    if (ready_ && !remote_) { const SlowPart slow("tickDragonFight"); tickDragonFight(); }
    // The water that flows: its updates that are due this tick.
    if (ready_ && !remote_) {  // ServerLevel.tick: the scheduled block ticks first, in the game's order, then the fluids
        renderer_.beginBatch();  // (lit and meshed once a tick, however many parts change)
        blockTicks_.tick([this](TickQueue::Owner owner, const TickQueue::Pos& p) {
            if (owner == TickQueue::kPhysics && physics_) physics_->runScheduled(p[0], p[1], p[2]);
            else if (owner == TickQueue::kRedstone && redstone_) redstone_->runScheduled(p[0], p[1], p[2]);
        }, [this](int x, int z) { return renderer_.level().isLoaded(x, z); });
        { const SlowPart slow("renderer_.endBatch"); renderer_.endBatch(); }
    }
    if (!remote_) { const SlowPart slow("tickFluids"); tickFluids(); }
    if (ready_) renderer_.beginBatch();
    if (ready_ && physics_) { const SlowPart slow("physics_.tick"); physics_->tick(); }
    if (ready_ && redstone_) { const SlowPart slow("redstone_.tick"); redstone_->tick(); }
    if (ready_) { const SlowPart slow("renderer_.endBatch"); renderer_.endBatch(); }
    if (ready_) { const SlowPart slow("tickContainers"); tickContainers(); }
    if (ready_) { const SlowPart slow("tickMaps"); tickMaps(), tickPanelMap(); }
    if (ready_) { const SlowPart slow("tickFrames"); tickFrames(); }
    if (ready_) { const SlowPart slow("tickHoppers"); tickHoppers(); }
    if (ready_) { const SlowPart slow("tickBlockAnims"); tickBlockAnims(); }
    if (ready_) { const SlowPart slow("particles_.tick"); particles_.tick(renderer_, player_.x, player_.y, player_.z); }
    if (ready_ && hook_) particles_.bobber({hook_->xo, hook_->yo, hook_->zo}, {hook_->x, hook_->y, hook_->z});
    if (ready_ && mobSim_) {  // FireworkRocketEntity.tick (client): a white spark behind a rocket every tick, thrown back at half its climb
        for (const Projectile& p : mobSim_->projectiles()) {
            if (p.kind != Projectile::Kind::Firework || p.age >= 100000) continue;
            const auto gauss = [&] { return static_cast<double>(randomFloat() + randomFloat() + randomFloat() - 1.5f) * 1.15; };
            particles_.spawn("firework", p.x, p.y, p.z, gauss() * 0.05, -p.vy * 0.5, gauss() * 0.05);
        }
    }
    if (ready_ && mobSim_) {  // AreaEffectCloud.clientTick: the swirl over the cloud (ponytail: a few a tick by its size, the game makes ~pi r^2)
        for (const EffectCloud& c : mobSim_->clouds()) {
            const std::uint32_t rgb = session::potionColor(c.potion);
            const int n = c.age < EffectCloud::kWait ? 1 : static_cast<int>(c.radius * 2.0f) + 1;
            for (int i = 0; i < n; ++i) {
                const double a = randomFloat() * 6.2831853, r = std::sqrt(randomFloat()) * c.radius;
                particles_.effect(c.x + std::cos(a) * r, c.y, c.z + std::sin(a) * r, 0.0, 0.0, 0.0, rgb);
            }
        }
        // LivingEntity.tickEffects (client): a mob with effects gives off one of their particles a time in 4 (15 when invisible), somewhere in its box.
        for (const Mob& m : mobSim_->mobs()) {
            const auto& fx = m.effects.all();
            if (fx.empty() || m.dead() || randomFloat() * (m.effects.level("invisibility") >= 0 ? 15.0f : 4.0f) >= 1.0f) continue;
            const std::string& effect = fx[std::min(fx.size() - 1, static_cast<std::size_t>(randomFloat() * static_cast<float>(fx.size())))].id;
            const std::uint32_t rgb = session::effectColor(effect);
            const double w = static_cast<double>(m.width), px = m.x + w * (randomFloat() * 2.0 - 1.0) * 0.5;
            const double py = m.y + static_cast<double>(m.height) * randomFloat(), pz = m.z + w * (randomFloat() * 2.0 - 1.0) * 0.5;
            if (effect != "freezing" || !particles_.generic("freezing", px, py, pz, 0.0, 0.0, 0.0, 0xFFFFFF)) particles_.effect(px, py, pz, 0.0, 0.0, 0.0, rgb);  // (it has a particle of its own)
        }
    }
}

// The mobs of a singleplayer world: what they need to know of the player and the day, then a tick of all of them.
// The water and the lava that flow: the updates that are due this tick, and then what the blocks they changed do to their neighbours (lava meeting water sets, water in the Nether boils).
void GameSession::tickFluids() {
    const auto set = [this](int bx, int by, int bz, Block b) {
        const Block old = renderer_.level().block(bx, by, bz);
        if (!renderer_.setBlock(bx, by, bz, b)) return false;
        fluidTouched_.push_back({bx, by, bz});
        const bool washed = !registry_->isAir(old) && !registry_->state(old).has(kStateLiquid) && registry_->state(b).block != registry_->state(old).block;
        if (washed && registry_->state(b).has(kStateWater) && gameRuleOn("block_drops")) collectDrop(old, bx, by, bz, ItemStack(), true);  // (WaterFluid.beforeDestroyingBlock)
        if (redstone_) redstone_->changed(bx, by, bz, old);
        if (washed || registry_->isAir(b)) supportPending_.push_back({bx, by, bz});  // (the rest of a flower, the cane beside water that has gone)
        return true;
    };
    renderer_.beginBatch();  // (a section is meshed once a tick, not once for every block of water that moved: a flood held the Wii up for seconds)
    fluids_.tick(renderer_.level(), set);
    lavaFluids_.tick(renderer_.level(), set);
    static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    for (std::size_t i = 0; i < fluidTouched_.size() && i < 256; ++i) {
        const std::array<int, 3> at = fluidTouched_[i];
        fluidReact(at[0], at[1], at[2]);
        // (a sponge that water flows up to takes it: SpongeBlock.neighborChanged)
        for (const auto& d : kDir) {
            const int nx = at[0] + d[0], ny = at[1] + d[1], nz = at[2] + d[2];
            if (ny >= kMinY && ny < kMaxY && registry_->type(renderer_.level().block(nx, ny, nz)).name == "sponge") absorbWater(nx, ny, nz);
        }
    }
    fluidTouched_.clear();
    settleSupport();
    renderer_.endBatch();
}

MobPlayer GameSession::mobView() {
    MobPlayer in;
    in.player = {player_.x, player_.y, player_.z};
    in.playerEyeY = player_.eyeY();
    in.playerYaw = player_.yaw;
    in.playerPitch = player_.pitch;
    in.playerTargetable = !dead_ && (info_.gameType == 0 || info_.gameType == 2);
    in.playerPushable = !dead_ && info_.gameType != 3 && mount_ == 0 && sleepTicks_ < 0;
    in.playerThere = !dead_ && info_.gameType != 3;
    in.playerClimbing = player_.wasOnClimbable();
    if (const Aabb box = player_.boundingBox(); sleepTicks_ < 0) in.playerWidth = static_cast<float>(box.maxX - box.minX), in.playerHeight = static_cast<float>(box.maxY - box.minY);
    else in.playerWidth = in.playerHeight = 0.2f;  // (LivingEntity.SLEEPING_DIMENSIONS)
    in.playerHealth = vitals_.health;
    in.playerSneaking = player_.sneaking;
    in.playerSprinting = player_.sprinting;
    in.playerSwimming = player_.isSwimming();
    in.playerSleeping = sleepTicks_ >= 0;
    if (in.playerSleeping) {
        const std::string_view way = registry_->get(renderer_.level().block(sleepBed_[0], sleepBed_[1], sleepBed_[2]), "facing");
        in.bedHead = sleepBed_;
        in.bedFoot = {sleepBed_[0] - (way == "east" ? 1 : way == "west" ? -1 : 0), sleepBed_[1], sleepBed_[2] - (way == "south" ? 1 : way == "north" ? -1 : 0)};
    }
    in.playerHero = effects_.level("hero_of_the_village") >= 0 && !dead_ && info_.gameType != 3;
    in.shoulderLand = !dead_ && info_.gameType != 3 && !player_.flying && !player_.inWater && player_.onGround && mount_ == 0;
    in.shoulderDrop = dead_ || info_.gameType == 3 || player_.fallDistance > 0.5 || player_.inWater || player_.flying || sleepTicks_ >= 0 || hurtTime_ > 0;
    in.playerVelocity = {player_.vx, player_.vy, player_.vz};
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {  // (#piglin_safe_armor)
        const ItemStack& worn = inventory_.item(slot);
        if (!worn.isEmpty() && worn.type().name.rfind("golden_", 0) == 0 && worn.type().armorSlot != EquipSlot::None) in.playerWearsGold = true;
    }
    in.playerLook = Look{player_.yaw, player_.pitch}.forward();
    in.mount = mount_;
    in.trading = tradingWith_;
    in.mountForward = mountForward_;
    in.mountStrafe = mountStrafe_;
    in.mountJump = mountJump_;
    in.playerEffects = static_cast<std::uint8_t>((effects_.level("slowness") >= 0 ? 1 : 0) | (effects_.level("poison") >= 0 ? 2 : 0) | (effects_.level("weakness") >= 0 ? 4 : 0));
    if (info_.gameType != 3 && !dead_ && !inventory_.selectedItem().isEmpty()) in.playerHolding = inventory_.selectedItem().type().name;
    return in;
}

void GameSession::tickMobs() {
    if (!mobSim_) return;
    const FramePart part(FramePart::kMobs);
    const Seated first(*this, 0);  // (and again, whatever is thrown in between: Mobs::tick changes seats)
    MobTick in;
    static_cast<MobPlayer&>(in) = mobView();
    in.level = &renderer_.level();
    in.gameTime = gameTime_;
    in.thundering = dimension_ == 0 && weather_.thunder(1.0) > 0.9f;  // (Level.isThundering)
    if (raid_.active && dimension_ == 0) in.raidCentre = raid_.center;
    in.difficulty = difficulty_;
    in.dayTime = dayTime_;
    in.dimension = dimension_;
    in.zombify = rules().piglinsZombify, in.heat = rules().snowGolemMelts;
    in.minY = rules().minY;
    in.roof = rules().ceiling ? std::min(kMaxY, rules().minY + rules().logicalHeight) - 2 : 0;
    in.monsterBlockLight = rules().monsterBlockLight, in.monsterLightMin = rules().monsterLightMin, in.monsterLightMax = rules().monsterLightMax;
    in.darkSteps = rules().sky != 0 || !rules().skylight ? 0.0f : (timeline_ ? timeline_->darkSteps(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_)).darkSteps);
    in.night = rules().sky == 0 && in.darkSteps >= 4.0f;  // (the hour's: a creaking and the bees do not go by the weather's dark)
    if (dimension_ == 0) in.darkSteps = weather_.darken(in.darkSteps);
    in.spectating = info_.gameType == 3;
    in.spawnMobs = gameRuleOn("spawn_mobs");
    in.spawnMonsters = gameRuleOn("spawn_monsters");
    in.mobGriefing = gameRuleOn("mob_griefing");
    in.maxCramming = std::atoi(gameRuleValue("max_entity_cramming").c_str());
    in.universalAnger = gameRuleOn("universal_anger");
    in.renderDistance = renderDistance();
    for (const auto& [pos, playing] : jukeboxes_) in.jukeboxes.push_back(pos);
    if (dimension_ == 0) in.worldSpawn = worldSpawn();
    in.isChunkRendered = [this](int cx, int cz) { return renderer_.isChunkRendered(cx, cz); };
    MobTick other;
    if (joined_) {
        const Seated second(*this, 1);
        other = in;  // (the world's part is the same)
        static_cast<MobPlayer&>(other) = mobView();
    }
    { const SlowPart slow("mobSim.tick"); mobSim_->tick(in, joined_ ? &other : nullptr); }
    if (in.maxCramming > 0 && mobSim_->playerCrowd() > in.maxCramming - 1 && rng_() % 4u == 0) hurt(6.0f, false, true, DamageKind::Generic, "cramming");
    for (const auto& [id, amount] : std::exchange(thorns_, {})) {
        if (const Mob* m = mobSim_->find(id); m != nullptr && !m->dead()) {
            const std::array<double, 3> at = {m->x, m->y, m->z};
            playWorldSound("enchant.thorns.hit", SoundSource::Players, 1.0f, 1.0f, &at);
            mobSim_->hurt(id, amount, player_.x, player_.z, 0.0f, true);
        }
    }
    tickDetectorRails();
    tickJukeboxes();
    tickBrushing();
    tickSculk();
    tickTrialSpawners();
    tickOminousItems();
    tickSpawners();
    tickVaults();
    tickCreakingHearts();
    if (gameRuleOn("mob_griefing")) {  // Mob.aiStep: a mob that can picks up what lies within a block of it (ponytail: one of a stack)
        for (Mob& m : mobSim_->mobs()) {
            if (!m.canPickUpLoot || m.dead()) continue;
            const Aabb reach = m.box();
            for (ItemEntity& e : itemEntities_.items()) {
                if (e.stack.isEmpty() || e.pickupDelay > 0 || e.x < reach.minX - 1.0 || e.x > reach.maxX + 1.0 || e.z < reach.minZ - 1.0 || e.z > reach.maxZ + 1.0 ||
                    e.y + ItemEntity::kSize < reach.minY || e.y > reach.maxY)
                    continue;
                ItemStack swapped;
                if (!mobSim_->offerItem(m, e.stack.copyWithCount(1), swapped)) continue;
                e.stack.shrink(1);
                if (e.stack.isEmpty()) e.stack = ItemStack();
                if (!swapped.isEmpty()) itemEntities_.spawn(std::move(swapped), m.x, m.y + 1.0, m.z, 0.0, 0.2, 0.0, 10, randomFloat() * 6.2831855f);
                const std::array<double, 3> at = {m.x, m.y, m.z};
                const float r1 = randomFloat();
                const float r2 = randomFloat();
                playWorldSound("entity.item.pickup", SoundSource::Players, 0.2f, ((r1 - r2) * 0.7f + 1.0f) * 2.0f, &at);
                break;
            }
        }
    }
    static const bool log = std::getenv("FALCON_MOB_LOG") != nullptr;  // (a test aid: what every mob does, once a second)
    if (log && gameTime_ % 20 == 0) {
        for (const Mob& m : mobSim_->mobs()) {
            std::printf("[mob] t=%lld %s #%d at %.1f %.1f %.1f hp %.1f %s%s%s path=%zu/%zu speed=%.2f fuse=%d\n", gameTime_, m.species->id.data(), m.id, m.x, m.y, m.z, static_cast<double>(m.health),
                        m.onGround ? "ground " : "air ", m.target != 0 ? "TARGET " : "", m.dead() ? "DEAD " : "", m.pathIndex, m.path.size(), static_cast<double>(m.moveSpeed), m.fuse);
        }
        std::printf("[mob] player %.1f %.1f %.1f health %.1f\n", player_.x, player_.y, player_.z, static_cast<double>(vitals_.health));
    }
}

// A mob's blow lands on the player: the damage, the knock back from where it came, and the tilt of the view towards it (LivingEntity.hurt, knockback and hurtDir).
// A shield held up for 5 ticks stops a blow or a shot from the front (LivingEntity.applyItemBlocking: the source within the half circle the
// player faces): no damage, the shield worn by 1 + the damage when that is 3 or more, its sound, and the attacker knocked back 0.5.
// A blow from an axe (Weapon.disable_blocking_for_seconds: 5) is still stopped but takes the shield down for 5 seconds (its break sound).
// Explosions in front are stopped the same way (Physics::Host::shieldBlocks). ponytail: other damage (fire, magic) is not blocked, as in the game.
bool GameSession::shieldBlocks(double fromX, double fromZ, float amount) {
    if (shieldTicks_ < 5) return false;
    const double yaw = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0;
    const double lx = -std::sin(yaw), lz = std::cos(yaw), sx = fromX - player_.x, sz = fromZ - player_.z;
    if (lx * sx + lz * sz <= 0.0) return false;
    ItemStack& shield = shieldOffhand_ ? inventory_.offhand() : inventory_.selectedItem();
    if (amount >= 3.0f && !creative()) wearItem(shield, 1 + static_cast<int>(std::floor(amount)), false);
    addStat("custom/damage_blocked_by_shield", std::lround(amount * 10.0f));
    playWorldSound("item.shield.block", SoundSource::Players, 1.0f, 0.8f + randomFloat() * 0.4f);
    if (mobSim_ && mobSim_->shot() != nullptr && advancementWaits("entity_hurt_player")) {
        AdvancementContext c;
        c.is("damage.type.tags", "is_projectile").is("damage.blocked", true);
        advancementEvent("entity_hurt_player", std::move(c));
    }
    return true;
}

void GameSession::mobHitsPlayer(float amount, double fromX, double fromZ, float knockback) {
    if (const int by = mobSim_ == nullptr ? 0 : mobSim_->attacker() != 0 ? mobSim_->attacker() : mobSim_->shooter(); by != 0 || (mobSim_ && mobSim_->shot() != nullptr)) hurtFrom(by);  // (LivingEntity.lastHurtByMob)
    if (shieldBlocks(fromX, fromZ, amount)) {
        if (const int attacker = mobSim_ ? mobSim_->attacker() : 0; attacker != 0) {
            if (const Mob* m = mobSim_->find(attacker)) {
                mobSim_->push(attacker, 0.5f, player_.x - m->x, player_.z - m->z);
                mobSim_->blockedByShield(attacker);
                if (m->mainHand.ends_with("_axe")) {
                    shieldTicks_ = -1;
                    shieldCooldown_ = 100;
                    playWorldSound("item.shield.break", SoundSource::Players, 0.8f, 0.8f + randomFloat() * 0.4f);
                }
            }
        }
        return;
    }
    if (amount <= 0.0f ? creative() : !hurt(amount, false, false, DamageKind::Generic, mobSim_ && mobSim_->shotCause() != nullptr ? mobSim_->shotCause() : "mob")) return;
    if (const int attacker = mobSim_ ? mobSim_->attacker() : 0; attacker != 0) {  // Thorns' post_attack: 15 % a level a piece, 1 to 5 damage back, 2 more wear
        for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
            ItemStack& piece = inventory_.item(slot);
            const int level = piece.isEmpty() ? 0 : enchantmentLevel(piece, "thorns");
            if (level <= 0 || randomFloat() >= 0.15f * static_cast<float>(level)) continue;
            thorns_.push_back({attacker, 1.0f + 4.0f * randomFloat()});
            wearItem(piece, 2, true);
        }
    }
    const double dx = fromX - player_.x, dz = fromZ - player_.z;
    const double length = std::sqrt(dx * dx + dz * dz);
    knockback *= 1.0f - std::clamp(static_cast<float>(equipment().apply(Attribute::KnockbackResistance, 0.0)), 0.0f, 1.0f);
    if (length > 1.0e-4 && knockback > 0.0f) {
        player_.vx = player_.vx / 2.0 - dx / length * static_cast<double>(knockback);
        player_.vz = player_.vz / 2.0 - dz / length * static_cast<double>(knockback);
        if (player_.onGround) player_.vy = std::min(0.4, player_.vy / 2.0 + static_cast<double>(knockback));
        hurtDirection_ = static_cast<float>(std::atan2(dz, dx) * 180.0 / 3.14159265358979 - static_cast<double>(player_.yaw));
    }
}

void GameSession::tickTime() {
    ++gameTime_;
    if (timeFrozen_ || timePaused_ || !gameRuleOn("advance_time")) return;
    timeFraction_ += timeRate_;
    const long long whole = static_cast<long long>(timeFraction_);
    dayTime_ += whole;
    timeFraction_ -= static_cast<double>(whole);
}

void GameSession::tickHud(double seconds) {
    hudTickAccumulator_ += std::max(seconds, 0.0);
    const int due = static_cast<int>(hudTickAccumulator_ / kTickSeconds);
    hudTickAccumulator_ -= due * kTickSeconds;
    for (int i = 0; i < std::min(due, kMaxTicksPerFrame); ++i) {
        highlight_.tick(inventory_.selectedItem(), services_.options.notificationDisplayTime);
        hand_.tick(inventory_.selectedItem(), inventory_.offhand(), player_.yaw, player_.pitch);
        if (joined_) {
            const Seated second(*this, 1);
            highlight_.tick(inventory_.selectedItem(), services_.options.notificationDisplayTime);
            hand_.tick(inventory_.selectedItem(), inventory_.offhand(), player_.yaw, player_.pitch);
        }
        if (chatFont_ != nullptr) chat_.tick(*chatFont_, services_.options);  // ages chat messages for the fade
        if (titleTime_ > 0 && --titleTime_ == 0) title_.clear(), subtitle_.clear();  // (Gui.tick)
        if (actionBarTime_ > 0) --actionBarTime_;
    }
}

// Player.drop. Thrown from the hand: out of the face, in the direction of the look, with a little spread. Scattered (what is lost at death): up and
// out in any direction.
void GameSession::dropFromPlayer(const ItemStack& stack, bool scatter) {
    if (stack.isEmpty()) return;
    ++droppedCount_;
    double vx, vy, vz;
    if (scatter) {
        const float f = randomFloat() * 0.5f, g = randomFloat() * 6.2831855f;
        vx = -std::sin(g) * f;
        vy = 0.2;
        vz = std::cos(g) * f;
    } else {
        const float degrees = 0.017453292f;
        const float sp = std::sin(player_.pitch * degrees), cp = std::cos(player_.pitch * degrees);
        const float sy = std::sin(player_.yaw * degrees), cy = std::cos(player_.yaw * degrees);
        const float k = randomFloat() * 6.2831855f, l = 0.02f * randomFloat();
        vx = static_cast<double>(-sy * cp * 0.3f) + std::cos(k) * l;
        vy = static_cast<double>(-sp * 0.3f + 0.1f + (randomFloat() - randomFloat()) * 0.1f);
        vz = static_cast<double>(cy * cp * 0.3f) + std::sin(k) * l;
    }
    itemEntities_.spawn(stack, player_.x, player_.eyeY() - 0.3, player_.z, vx, vy, vz, 40, randomFloat() * 6.2831855f).thrower = -1;
}

// Fades linearly with the distance from the head: gone at 16 blocks (more for a louder sound).
double GameSession::soundReach(float volume, const std::array<double, 3>& at) const {
    const auto heard = [&](const Player& by) {
        const auto head = by.eye();
        const double dx = at[0] - head[0], dy = at[1] - head[1], dz = at[2] - head[2];
        const double range = 16.0 * std::max(1.0f, volume);
        return std::clamp(1.0 - std::max(0.0, std::sqrt(dx * dx + dy * dy + dz * dz) - 1.0) / (range - 1.0), 0.0, 1.0);
    };
    return joined_ ? std::max(heard(player_), heard(*otherPlayer())) : heard(player_);  // (both listen to the one TV)
}

std::uint64_t GameSession::startWorldSound(const std::string& event, SoundSource source, float volume, float pitch, const std::array<double, 3>* at) {
    if (sculkEars_ && !remote_) soundVibration(event, source, pitch, at);
    if (subtitles_.listening() && services_.sounds.calculateVolume(volume, source) > 0.0f) {  // (SoundEngine.play tells its listeners of what is in range)
        const SoundEvent* found = services_.sounds.registry().find(event);
        const float range = 16.0f * std::max(1.0f, volume);
        const auto head = player_.eye();
        const std::array<double, 3> where = at != nullptr ? *at : std::array<double, 3>{head[0], head[1], head[2]};
        const double dx = where[0] - head[0], dy = where[1] - head[1], dz = where[2] - head[2];
        if (found != nullptr && !found->subtitle.empty() && dx * dx + dy * dy + dz * dz < static_cast<double>(range) * range) {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
            subtitles_.onPlay(found->subtitle, where, range, now);
        }
    }
    if (at != nullptr) {
        const double reach = soundReach(volume, *at);
        if (reach <= 0.0) return 0;
        volume *= static_cast<float>(reach);
    }
    pitch = std::clamp(pitch, 0.5f, 2.0f);
    // (a server plays the player's own sounds, a burp, at the player's feet)
    const bool onPlayer = at == nullptr || (std::hypot((*at)[0] - player_.x, (*at)[2] - player_.z) < 0.5 && std::abs((*at)[1] - player_.y) < 2.0);
    const int remoteMs = seat_ == 0 ? remoteCue(event, onPlayer, byHand_) : 0;  // (the speaker is the first player's Remote)
    static const bool log = std::getenv("FALCON_SOUND_LOG") != nullptr;  // (for tests, which run muted: what would have been heard)
    if (log) falcon::log::line("sound %s volume %.2f pitch %.2f%s\n", event.c_str(), static_cast<double>(volume), static_cast<double>(pitch), remoteMs > 0 ? " (Wii Remote)" : "");
    const std::uint64_t voice = services_.sounds.play(event, source, volume, pitch, false, remoteMs);
    if (at != nullptr && !onPlayer) services_.sounds.setPan(voice, panTo((*at)[0], (*at)[2]), behindMe((*at)[0], (*at)[2]));  // ponytail: where it was as it began (but for followingSounds_)
    return voice;
}

float GameSession::panTo(double x, double z) const {
    const double dx = x - player_.x, dz = z - player_.z, away = std::hypot(dx, dz), turn = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0;
    if (away < 1.0e-6) return 0.0f;
    return static_cast<float>(-(dx * std::cos(turn) + dz * std::sin(turn)) / away * std::min(1.0, away));  // (facing south, west is on the right)
}

float GameSession::behindMe(double x, double z) const {
    const double dx = x - player_.x, dz = z - player_.z, away = std::hypot(dx, dz), turn = static_cast<double>(player_.yaw) * 3.14159265358979 / 180.0;
    return away < 1.0e-6 ? 0.0f : static_cast<float>(std::max(0.0, (dx * std::sin(turn) - dz * std::cos(turn)) / away));
}

void GameSession::playBlockSound(Block block, const char* kind, SoundMix mix, SoundSource source, const std::array<double, 3>* at) {
    const std::string& set = registry_->type(block).sound;
    if (set.empty()) return;
    playWorldSound(blockSoundEvent(set, kind), source, mix.volume, mix.pitch, at);
}

// Entity.applyMovementEmissionAndPlaySound for the player. Nothing sounds while flying or while sneaking on the ground (Player.getMovementEmission);
// otherwise the walked distance runs the clock, and a step is due when it passes the next mark: on a block (not air), with the feet on the ground
// (or edging along while sneaking), not swimming. In water the step is a swimming sound and a muffled step.
void GameSession::footsteps(bool sneakKey) {
    if (sneakKey && player_.onGround && gameTime_ % 10 == 0 && (player_.x != player_.xo || player_.z != player_.zo)) sneakPast();
    if (player_.flying || player_.spectator || (player_.onGround && sneakKey)) return;
    const double dx = player_.x - player_.xo, dz = player_.z - player_.zo;
    stepClock_.add(std::hypot(dx, dz));
    if (!stepClock_.due()) return;
    const int bx = static_cast<int>(std::floor(player_.x)), by = static_cast<int>(std::floor(player_.y - 0.2)), bz = static_cast<int>(std::floor(player_.z));
    const Block under = renderer_.level().block(bx, by, bz);
    if (registry_->isAir(under)) return;  // (the clock keeps running: the first step on the ground that is met sounds at once)
    const BlockType& type = registry_->type(under);
    const bool onFoot = (player_.onGround || (player_.sneaking && player_.y == player_.yo)) && !player_.isSwimming();
    if (onFoot) {
        stepClock_.played();
        if (!dampensVibrations(under)) vibration(player_.x, player_.y + 0.1, player_.z, 1);  // (GameEvent.STEP: not while sneaking, which never gets here)
        if (type.name == "sculk_shrieker") shriek(bx, by, bz);  // (SculkShriekerBlock.stepOn)
        if (player_.inWater) {  // Player.playStepSound: waterSwimSound, then the muffled step
            const float volume = std::min(1.0f, std::sqrt(static_cast<float>(player_.vx * player_.vx * 0.2 + player_.vy * player_.vy + player_.vz * player_.vz * 0.2)) * 0.4f);
            playWorldSound("entity.player.swim", SoundSource::Players, volume, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
            const SoundMix mix = mutedStepMix(type.soundVolume, type.soundPitch);
            playBlockSound(under, "step", mix, SoundSource::Players);
        } else {
            // A thin block on top (snow, a moss carpet) is what the foot lands on, so it sounds instead of the one below.
            Block sounding = under;
            const Block above = renderer_.level().block(bx, by + 1, bz);
            if (!registry_->isAir(above)) {
                const std::string& n = registry_->type(above).name;
                if (n == "snow" || n == "moss_carpet" || n == "pale_moss_carpet") sounding = above;
            }
            const BlockType& stepType = registry_->type(sounding);
            playBlockSound(sounding, "step", stepMix(stepType.soundVolume, stepType.soundPitch), SoundSource::Players);
            if (crystalSoundBlock(type.name) && gameTime_ >= crystalStepAt_ + 20) {
                float volume = 0.0f, pitch = 0.0f;
                crystalStep(crystalIntensity_, static_cast<int>(std::min<long long>(gameTime_ - crystalStepAt_, 100000)), randomFloat(), volume, pitch);
                crystalStepAt_ = gameTime_;
                playWorldSound("block.amethyst_block.chime", SoundSource::Players, volume, pitch);
            }
        }
    } else if (player_.inWater) {
        stepClock_.played();
        const float volume = std::min(1.0f, std::sqrt(static_cast<float>(player_.vx * player_.vx * 0.2 + player_.vy * player_.vy + player_.vz * player_.vz * 0.2)) * 0.4f);
        playWorldSound("entity.player.swim", SoundSource::Players, volume, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
    }
}

// Entity.doWaterSplashEffect: the harder it came down, the louder the splash (and the bigger one from 1.25 blocks a tick).
void GameSession::splash(double vx, double vy, double vz) {
    const float volume = std::min(1.0f, std::sqrt(static_cast<float>(vx * vx * 0.2 + vy * vy + vz * vz * 0.2)) * 0.2f);
    playWorldSound(volume < 0.25f ? "entity.player.splash" : "entity.player.splash.high_speed", SoundSource::Players, volume, 1.0f + (randomFloat() - randomFloat()) * 0.4f);
}

// LivingEntity.causeFallDamage: the cry for the size of the fall, the block's fall sound, then the hurt itself.
// LivingEntity.checkFallDamage: past three blocks the block landed on throws up bits of itself, more the longer the fall (30 to 375).
void GameSession::landingBits(double x, double y, double z, double fell) {
    const Block under = renderer_.level().block(static_cast<int>(std::floor(x)), static_cast<int>(std::floor(y - 0.2)), static_cast<int>(std::floor(z)));
    if (registry_->isAir(under) || services_.options.particles == ParticleStatus::Minimal) return;
    static const int share = std::getenv("FALCON_LOW_MEM") != nullptr ? 4 : 1;  // ponytail: a quarter of them on the Wii, whose particle list is a quarter as long
    int count = static_cast<int>(150.0 * std::min(0.2 + (fell - 3.0) / 15.0, 2.5)) / share;
    if (services_.options.particles == ParticleStatus::Decreased) count /= 3;
    const auto speed = [this] {
        const float a = randomFloat(), b = randomFloat(), c = randomFloat();
        return (static_cast<double>(a + b + c) - 1.5) * 2.0 * 0.15;  // (near enough a gaussian of 1)
    };
    for (int i = 0; i < count; ++i) {
        const double vx = speed(), vy = speed(), vz = speed();
        particles_.blockBit(under, x, y, z, vx, vy, vz);
    }
}

void GameSession::fallDamage(int damage) {
    if (!gameRuleOn("fall_damage")) return;
    playWorldSound(fallDamageEvent(damage), SoundSource::Players, 1.0f, 1.0f);
    const Block under = renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.2)), static_cast<int>(std::floor(player_.z)));
    if (!registry_->isAir(under)) {
        const BlockType& type = registry_->type(under);
        playBlockSound(under, "fall", fallMix(type.soundVolume, type.soundPitch), SoundSource::Players);
    }
    hurt(static_cast<float>(damage), false, true, DamageKind::Fall, registry_->type(under).name == "pointed_dripstone" || registry_->type(under).name == "icicle" ? "stalagmite" : "fall");
}

// Player.hurtArmor (LivingEntity.doHurtEquipment): every worn armour piece wears by a quarter of the hit, at least 1.
void GameSession::damageArmor(float damage) {
    if (damage <= 0.0f) return;
    const int points = static_cast<int>(std::max(1.0f, damage / 4.0f));
    for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
        ItemStack& piece = inventory_.item(slot);
        if (!piece.isEmpty() && piece.type().armorSlot != EquipSlot::None) wearItem(piece, points, true);
    }
}

const AttributeBonuses& GameSession::equipment() {
    equipment_.update({&inventory_.selectedItem(), &inventory_.item(Inventory::kOffhand), &inventory_.item(Inventory::kFeet), &inventory_.item(Inventory::kLegs),
                       &inventory_.item(Inventory::kChest), &inventory_.item(Inventory::kHead)});
    return equipment_;
}

float GameSession::armorPoints() { return std::clamp(static_cast<float>(equipment().apply(Attribute::Armor, 0.0)), 0.0f, 30.0f); }

float GameSession::armorToughness() { return std::clamp(static_cast<float>(equipment().apply(Attribute::ArmorToughness, 0.0)), 0.0f, 20.0f); }

bool GameSession::hurt(float amount, bool bypassCooldown, bool bypassArmor, DamageKind kind, const char* cause) {
    if ((!survivalBars() && (kind != DamageKind::Void || remote_)) || dead_ || amount <= 0.0f) return false;  // creative and spectator players cannot be hurt, but by the void
    const float raw = amount;
    if (!bypassArmor) {  // CombatRules.getDamageAfterAbsorb: armor takes up to four fifths of a hit (more of a small one), toughness helps against big ones
        const float armor = armorPoints();
        if (armor > 0.0f) {
            const float f = 2.0f + armorToughness() / 4.0f;
            const float g = std::clamp(armor - amount / f, armor * 0.2f, 20.0f);
            amount *= 1.0f - g / 25.0f;
        }
    }
    if (const int r = effects_.level("resistance"); r >= 0 && kind != DamageKind::Void) {  // (CombatRules: 20 % a level)
        const float before = amount;
        amount = std::max(0.0f, amount * static_cast<float>(25 - (r + 1) * 5) / 25.0f);
        addStat("custom/damage_resisted", std::lround((before - amount) * 10.0f));
    }
    if (kind != DamageKind::Void) {  // CombatRules.getDamageAfterMagicAbsorb: the armour's damage_protection (at most 20), 4 % a point
        int points = 0;
        for (const int slot : {Inventory::kFeet, Inventory::kLegs, Inventory::kChest, Inventory::kHead}) {
            const ItemStack& piece = inventory_.item(slot);
            if (piece.isEmpty() || piece.components.find("enchantments") == std::string::npos) continue;
            points += enchantmentLevel(piece, "protection");
            if (kind == DamageKind::Fire) points += 2 * enchantmentLevel(piece, "fire_protection");
            if (kind == DamageKind::Explosion) points += 2 * enchantmentLevel(piece, "blast_protection");
            if (kind == DamageKind::Projectile) points += 2 * enchantmentLevel(piece, "projectile_protection");
            if (kind == DamageKind::Fall) points += 3 * enchantmentLevel(piece, "feather_falling");
        }
        if (points > 0) amount *= 1.0f - static_cast<float>(std::min(points, 20)) / 25.0f;
    }
    if (amount <= 0.0f) return false;
    float applied = amount;
    if (!bypassCooldown && invulnerableTime_ > 10) {  // LivingEntity.hurtServer: in the half second after a hit only a stronger one counts, for the difference
        if (amount <= lastHurt_) return false;
        applied = amount - lastHurt_;
        lastHurt_ = amount;
    } else {
        lastHurt_ = amount;
        invulnerableTime_ = 20;
        hurtTime_ = 10;
        hurtDirection_ = randomFloat() < 0.5f ? 0.0f : 180.0f;  // (a hit with no attacker tilts the view to a random side)
        const std::string_view by = cause != nullptr ? cause : "";
        const char* const cry = kind == DamageKind::Fire ? "entity.player.hurt_on_fire" : by == "drown" ? "entity.player.hurt_drown"  // (Player.getHurtSound: the damage type's effects)
                                : by == "freeze" ? "entity.player.hurt_freeze" : by == "sweetBerryBush" ? "entity.player.hurt_sweet_berry_bush" : "entity.player.hurt";
        if (vitals_.health - applied > 0.0f) playWorldSound(cry, SoundSource::Players, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f);
    }
    if (!bypassArmor) damageArmor(raw * applied / amount);  // (Player.hurtArmor, on the part of the hit that counts)
    stats_["custom/damage_taken"] += static_cast<std::int64_t>(std::lround(applied * 10.0f));
    if (!bypassArmor && !bypassCooldown) causeExhaustion(0.1f);  // (the generic damage type's exhaustion: falls, the void and starving have none)
    if (absorption_ > 0.0f) {  // (the absorption hearts go first)
        const float taken = std::min(absorption_, applied);
        absorption_ -= taken;
        applied -= taken;
        addStat("custom/damage_absorbed", std::lround(taken * 10.0f));
    }
    vitals_.health = std::max(0.0f, vitals_.health - applied);
    hurtCause_ = cause != nullptr ? cause : kind == DamageKind::Fall ? "fall" : kind == DamageKind::Fire ? "onFire" : kind == DamageKind::Explosion ? "explosion" : kind == DamageKind::Void ? "outOfWorld" : "generic";
    hurtByMob_ = !hurtWho_.empty() && playerHurtAt_ == gameTime_ && cause != nullptr && kind != DamageKind::Fall && kind != DamageKind::Fire;
    combat_.add({kind == DamageKind::Fall, kind == DamageKind::Void, kind == DamageKind::Fall ? static_cast<double>(raw) + player_.attributes.safeFallDistance : player_.fallDistance, applied,
                 fellFrom_, hurtByMob_ ? hurtWho_ : std::string(), hurtByMob_ ? hurtWith_ : std::string()}, gameTime_);
    if (vitals_.health <= 0.0f && (kind == DamageKind::Void || !useTotem())) die();
    if (!dead_ && mobSim_) mobSim_->infestedHurt(effects_, player_.x, player_.y + 0.9, player_.z);
    return true;
}

// The statistics and the advancements, once a tick (Player.checkMovementStatistics and the counters of ServerStatsCounter): the time, then how far the player went this tick and
// by what means, in centimetres, and every second the advancements are checked against what the player has.
void GameSession::tickStatistics(bool jumped) {
    tickCriteria();
    if (player_.wasOnClimbable()) {
        const Block on = renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)));
        fellFrom_ = registry_->isAir(on) ? std::string() : registry_->type(on).name;
    } else if (player_.onGround || player_.inWater) {
        fellFrom_.clear();
    }
    if (mobSim_) {
        addStat("custom/damage_dealt_resisted", std::lround(std::exchange(mobSim_->dealtResisted, 0.0f) * 10.0f));
        addStat("custom/damage_dealt_absorbed", std::lround(std::exchange(mobSim_->dealtAbsorbed, 0.0f) * 10.0f));
    }
    ++stats_["custom/play_time"];
    ++stats_["custom/total_world_time"];
    ++stats_["custom/time_since_death"];
    if (jumped) {
        ++stats_["custom/jump"];
        causeExhaustion(player_.sprinting ? 0.2f : 0.05f);  // Player.jumpFromGround
    }
    if (player_.sneaking) ++stats_["custom/sneak_time"];
    stats_["custom/time_since_rest"] = ticksSinceRest_;
    const std::array<double, 3> now = {player_.x, player_.y, player_.z};
    if (statPositionKnown_) {
        const double dx = now[0] - statPosition_[0], dy = now[1] - statPosition_[1], dz = now[2] - statPosition_[2];
        const double flat = std::hypot(dx, dz), far = std::hypot(flat, dy);
        if (flat < 10.0 && std::abs(dy) < 10.0) {  // (a jump of more than that is a teleport or a portal, not a walk)
            const auto add = [this](const char* key, double centimetres) {
                const auto cm = static_cast<std::int64_t>(std::lround(centimetres));
                if (cm > 0) stats_[key] += cm;
            };
            // (Player.checkMovementStatistics: 0.01 of exhaustion a block in the water, 0.1 a block sprinting on the ground, none for walking, flying or falling;
            // riding, Player.checkRidingStatistics: the way by what is ridden)
            if (mount_ != 0 || riding()) {
                const Mob* mount = mobSim_ && mount_ != 0 ? mobSim_->find(mount_) : nullptr;
                const std::string_view kind = mount != nullptr ? std::string_view(mount->species->id) : std::string_view();
                if (kind.ends_with("minecart")) add("custom/minecart_one_cm", far * 100.0);
                else if (kind.ends_with("boat") || kind.ends_with("raft")) add("custom/boat_one_cm", far * 100.0);
                else if (kind == "pig") add("custom/pig_one_cm", far * 100.0);
                else if (kind == "nautilus" || kind == "zombie_nautilus") add("custom/nautilus_one_cm", far * 100.0);
                else if (kind == "strider") add("custom/strider_one_cm", far * 100.0);
                else if (kind == "happy_ghast") add("custom/happy_ghast_one_cm", far * 100.0);
                else if (kind.ends_with("horse") || kind == "donkey" || kind == "mule" || kind == "camel" || kind == "camel_husk") add("custom/horse_one_cm", far * 100.0);
            } else if (player_.isVisuallySwimming() && player_.inWater) {
                add("custom/swim_one_cm", far * 100.0);
                causeExhaustion(0.01f * static_cast<float>(far));
            } else if (player_.isUnderWater()) {
                add("custom/walk_under_water_one_cm", far * 100.0);
                causeExhaustion(0.01f * static_cast<float>(far));
            } else if (player_.inWater) {
                add("custom/walk_on_water_one_cm", flat * 100.0);
                causeExhaustion(0.01f * static_cast<float>(flat));
            } else if (player_.wasOnClimbable()) {
                if (dy > 0.0) add("custom/climb_one_cm", dy * 100.0);
            } else if (player_.onGround) {
                if (player_.sprinting) {
                    add("custom/sprint_one_cm", flat * 100.0);
                    causeExhaustion(0.1f * static_cast<float>(flat));
                }
                else if (player_.sneaking) add("custom/crouch_one_cm", flat * 100.0);
                else add("custom/walk_one_cm", flat * 100.0);
            } else if (player_.isFallFlying()) {
                add("custom/aviate_one_cm", far * 100.0);
            } else if (flat * 100.0 > 25.0) {
                add("custom/fly_one_cm", flat * 100.0);
            }
            if (dy < 0.0 && mount_ == 0 && !riding() && !player_.onGround && !player_.inWater && !player_.flying && !player_.isFallFlying()) add("custom/fall_one_cm", -dy * 100.0);
        }
    }
    statPosition_ = now;
    statPositionKnown_ = true;
    { const SlowPart slow("tickAdvancements"); tickAdvancements(); }
    if (gameTime_ % 20 == 0) { const SlowPart slow("checkAdvancements"); checkAdvancements(); }
}

bool GameSession::recipeSeen(const std::string& id) {
    if (!remote_) return newRecipes_.erase(id) != 0;
    const auto it = serverRecipes_.find(std::atoi(id.c_str()));
    if (it == serverRecipes_.end() || (it->second.flags & 2) == 0) return false;
    it->second.flags &= ~2;
    remote_->sendRecipeSeen(it->first);
    return true;
}

// The recipes the held items open. ponytail: checked once a second (and as the crafting screen opens), not at each pickup.
void GameSession::unlockRecipes() {
    if (remote_) return;
    std::vector<Item> held;
    for (int slot = 0; slot < Inventory::kSize; ++slot) {
        if (!inventory_.item(slot).isEmpty()) held.push_back(inventory_.item(slot).item);
    }
    std::vector<Item> fresh;
    std::set<std::string> before;
    if (!recipes_.empty()) before = recipes_;
    if (const auto recipes = currentRecipeManager()) unlockByIngredients(*recipes, held, recipes_, &fresh);
    if (!fresh.empty()) std::set_difference(recipes_.begin(), recipes_.end(), before.begin(), before.end(), std::inserter(newRecipes_, newRecipes_.end()));
    if (!fresh.empty()) recipeToast_.add(fresh);
}

void GameSession::die() {
    ++stats_["custom/deaths"];
    stats_["custom/time_since_death"] = 0;
    if (const Mob* by = mobSim_ && playerHurtBy_ != 0 && gameTime_ - playerHurtAt_ <= 100 ? mobSim_->find(playerHurtBy_) : nullptr) {  // (LivingEntity.getKillCredit)
        ++stats_["killed_by/" + std::string(by->species->id)];
        mobAdvancement("entity_killed_player", *by, {}, 0.0f);
    }
    if (mount_ != 0) dismount();
    dead_ = true;
    lastDeath_ = std::array<int, 3>{static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z))};
    lastDeathDimension_ = remote_ ? remoteDimension_ : dimension_;
    ticksSinceRest_ = 0;  // (Player.die resets TIME_SINCE_REST)
    deathRequested_ = true;
    playWorldSound("entity.player.death", SoundSource::Players, 1.0f, 1.0f + (randomFloat() - randomFloat()) * 0.2f);
    if (remote_) return;  // (on a server what the player carried is dropped by it)
    tellDeath();
    if (mobSim_) {
        mobSim_->deathEffects(effects_, player_.x, player_.y, player_.z, 1.8, true);
        if (gameRuleOn("forgive_dead_players")) mobSim_->forgivePlayer();
        if (gameRuleOn("ender_pearls_vanish_on_death")) mobSim_->dropPearls();
    }
    if (!gameRuleOn("keep_inventory") && info_.gameType != 3) {  // Player.getBaseExperienceReward: 7 points a level, 100 at most; the rest is lost
        const int points = std::min(vitals_.level * 7, 100);
        if (!catalystTakes(points, player_.x, player_.y, player_.z)) orbs_.award(player_.x, player_.y, player_.z, points);
        vitals_.level = 0;
        vitals_.progress = 0.0f;
    }
    // Inventory.dropAll: everything the player carried is scattered where they died (unless the game rule keep_inventory is on).
    for (int slot = 0; slot < Inventory::kSize && !gameRuleOn("keep_inventory"); ++slot) {
        ItemStack& stack = inventory_.item(slot);
        if (stack.isEmpty()) continue;
        if (enchantmentLevel(stack, "vanishing_curse") == 0) dropFromPlayer(stack, true);  // (EnchantmentEffectComponents.PREVENT_EQUIPMENT_DROP)
        stack = ItemStack();
    }
}

void GameSession::freshBody() {
    dead_ = false;
    effects_.clear();
    absorption_ = 0.0f;
    frozenTicks_ = nausea_ = totemTicks_ = 0;
    refreshMaxHealth();
    vitals_.health = vitals_.maxHealth;
    vitals_.food = 20;
    vitals_.saturation = 5.0f;
    exhaustion_ = 0.0f;
    airSupply_ = 300;
    invulnerableTime_ = hurtTime_ = regenTimer_ = 0;
    lastHurt_ = 0.0f;
    lastHealthShown_ = displayHealth_ = static_cast<int>(vitals_.maxHealth);
}

void GameSession::respawn() {
    if (remote_) {  // ServerboundClientCommandPacket PERFORM_RESPAWN: the server puts the player back (a position, the health, the inventory) and says so
        remote_->sendRespawn();
        dead_ = false;
        vitals_.health = vitals_.maxHealth;
        hurtTime_ = invulnerableTime_ = 0;
        return;
    }
    freshBody();
    goToRespawnPoint(true);
}

// ServerPlayer.findRespawnPositionAndUseSpawnBlock: beside the bed that set the respawn point, if it is still there (a bed whose chunk is
// not in, or one left in the Overworld while the player died elsewhere, is trusted); else the world spawn, with a word about the bed.
// `useCharge`: an anchor gives a charge for it (after a death, not on the way home from the End).
void GameSession::goToRespawnPoint(bool useCharge) {
    std::array<double, 3> at = worldSpawn();
    if (anchorSpawn_ && bedSpawn_) {  // over to the anchor; what it is by now is seen once its place has loaded (tickAnchorRespawn)
        const auto& b = *bedSpawn_;
        sleepTicks_ = -1;
        stepClock_ = StepClock();
        player_.setPosition(b[0] + 0.5, b[1] + 1.0, b[2] + 0.5);
        player_.vx = player_.vy = player_.vz = 0.0;
        player_.fallDistance = 0.0;
        player_.lastFallDamage = 0;
        anchorDue_ = true;
        anchorFree_ = !useCharge;
        if (dimension_ != 1) travelTo(1, b[0] + 0.5, b[1] + 1.0, b[2] + 0.5, false);
        else holdForLoading();
        return;
    }
    if (bedSpawn_) {
        const auto& b = *bedSpawn_;
        if (dimension_ != 0 || !renderer_.level().isLoaded(b[0], b[2])) {
            at = {b[0] + 0.5, b[1] + 0.5625, b[2] + 0.5};
        } else if (bedHead(b[0], b[1], b[2])) {
            at = standUpBeside(b);
        } else {
            addChatMessage(services_.language.get("block.minecraft.spawn.not_valid"));
            bedSpawn_.reset();
        }
    }
    sleepTicks_ = -1;
    player_.setPosition(at[0], at[1], at[2]);
    if (!bedSpawn_ && dimension_ == 0 && !remote_) spreadFromSpawn();
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    player_.lastFallDamage = 0;
    stepClock_ = StepClock();
    if (dimension_ != 0) {  // (home: the Overworld)
        spreadPending_ = !bedSpawn_;  // (round the spawn, once it is in)
        travelTo(0, at[0], at[1], at[2], false);
    }
}

// DetectorRailBlock: powered when a minecart comes onto it; it looks again every 20 ticks and lets go when none is (Redstone::runScheduled).
void GameSession::tickDetectorRails() {
    std::erase_if(detectorsHit_, [this](const auto& hit) { return hit.second < gameTime_ - 1; });
    for (const auto& [p, when] : detectorsHit_) {
        const Block b = renderer_.level().block(p[0], p[1], p[2]);
        if (registry_->type(b).name != "detector_rail" || registry_->get(b, "powered") == "true") continue;
        setBlock(p[0], p[1], p[2], registry_->with(b, "powered", "true"));
        if (redstone_) redstone_->later(p[0], p[1], p[2], 20);
    }
}

// Riding a mob here: the player gives it the keys (a boat's paddles too); the mob sim moves it, then positionRider seats the player. Sneaking
// gets off beside it.
void GameSession::tickMount(const PlayerInput& input) {
    const Mob* m = mobSim_ ? mobSim_->find(mount_) : nullptr;
    if (m == nullptr || m->dead() || input.shift || dead_ || (m->boat && m->boat->sunk)) {
        dismount();
        return;
    }
    mountForward_ = (input.forward ? 1.0f : 0.0f) - (input.backward ? 1.0f : 0.0f);
    mountStrafe_ = (input.left ? 1.0f : 0.0f) - (input.right ? 1.0f : 0.0f);
    const std::string_view kind = m->species->id;
    const bool nautilus = kind == "nautilus" || kind == "zombie_nautilus";
    if (nautilus && (gameTime_ % 40 == 0 || effects_.level("breath_of_the_nautilus") < 0)) addEffect({"breath_of_the_nautilus", 0, 60});  // (AbstractNautilus.applyEffects)
    if (m->saddled && ((horseFamily(m->species->id) && !isLlama(kind)) || nautilus)) mountJump_ = ridingJump_.tick(input.jump);
    else if (kind == "happy_ghast") ridingJump_ = {}, mountJump_ = input.jump ? 1.0f : 0.0f;  // (held: it rises)
    else ridingJump_ = {}, mountJump_ = 0.0f;
    player_.yawO = player_.yaw;  // (the view turns with a boat between two ticks: camera())
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
}

// Entity.positionRider, after the mount's own tick as in the game: the rider's last place is the seat of the last tick and its new one the
// seat now, so between two ticks the camera and the rider are where the mount is drawn (no setPosition: that would drop the last place).
void GameSession::positionRider() {
    const Mob* m = mobSim_ ? mobSim_->find(mount_) : nullptr;
    if (m == nullptr) return;
    std::array<double, 3> seat = {m->x, m->y + Mobs::seatHeight(*m) - 0.6, m->z};  // (less the 0.6 a player hangs below the attachment point)
    if (const double ahead = Mobs::seatAhead(*m), yaw = static_cast<double>(m->yaw) * 3.14159265358979 / 180.0; ahead != 0.0) seat[0] -= std::sin(yaw) * ahead, seat[2] += std::cos(yaw) * ahead;
    if (m->boat) seat = m->boat->seat(std::string_view(m->species->id).find("raft") != std::string_view::npos, 0, m->passenger != 0 ? 2 : 1);
    player_.xo = player_.x, player_.yo = player_.y, player_.zo = player_.z;
    player_.x = seat[0], player_.y = seat[1], player_.z = seat[2];
    if (m->boat) {  // (AbstractBoat.positionRider: the rider turns with the boat)
        player_.yaw += m->boat->deltaRotation;
        clampRiderYaw(m->boat->yaw);
    }
}

void GameSession::dismount() {
    const Mob* m = mobSim_ ? mobSim_->find(mount_) : nullptr;
    if (mount_ != 0) vibration(player_.x, player_.y, player_.z, 5);  // (GameEvent.ENTITY_DISMOUNT)
    mount_ = 0;
    mountForward_ = mountStrafe_ = 0.0f;
    mountJump_ = 0.0f;
    ridingJump_ = {};
    if (m == nullptr) return;
    if ((m->species->traits & kMobCushion) != 0) {  // Cushion.getDismountLocationForPassenger: up on top of it
        player_.setPosition(m->x, m->y + 0.25, m->z);
        const std::array<double, 3> at = {m->x, m->y, m->z};
        if (!m->dead()) playWorldSound("entity.cushion.get_up", SoundSource::Players, 1.0f, 1.0f, &at);
        return;
    }
    if (!remote_ && std::string_view(m->species->id) == "happy_ghast" && !m->dead()) {  // (HappyGhast.removePassenger)
        const std::array<double, 3> at = {m->x, m->y, m->z};
        playWorldSound("entity.happy_ghast.harness_goggles_up", SoundSource::Neutral, 1.0f, 1.0f, &at);
    }
    // (DismountHelper, simplified: beside it, to the left of where it faces, on the ground there)
    const double yaw = static_cast<double>(m->yaw) * 3.14159265358979 / 180.0;
    const double x = m->x + std::cos(yaw) * (static_cast<double>(m->width) / 2.0 + 0.5), z = m->z + std::sin(yaw) * (static_cast<double>(m->width) / 2.0 + 0.5);
    player_.setPosition(x, m->y, z);
}

// LivingEntity.baseTick: with the eyes under water a player who can drown loses a point of air a tick; at -20 the air is reset to 0 and the player takes 2 damage (through armor), and again
// every second after that. Out of the water the air comes back, 4 a tick, up to 300.
void GameSession::tickAir() {
    constexpr int kMaxAir = 300;
    {  // BubbleColumnAmbientSoundHandler: a whoosh on the way in
        const Block in = renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y + 0.4)), static_cast<int>(std::floor(player_.z)));
        const int column = !isBlockNamed(in, "bubble_column") || info_.gameType == 3 ? 0 : registry_->get(in, "drag") == "true" ? 2 : 1;
        if (column != 0 && bubbleColumnIn_ == 0) playWorldSound(column == 2 ? "block.bubble_column.whirlpool_inside" : "block.bubble_column.upwards_inside", SoundSource::Players, 1.0f, 1.0f);
        bubbleColumnIn_ = column;
    }
    if (remote_ || dead_) return;
    const bool breathing = effects_.level("water_breathing") >= 0 || effects_.level("conduit_power") >= 0;
    const bool bubbles = player_.isUnderWater() && isBlockNamed(renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.eyeY())), static_cast<int>(std::floor(player_.z))), "bubble_column");
    const bool under = player_.isUnderWater() && !bubbles;  // (LivingEntity.baseTick: a bubble column has air to breathe)
    if (under && !breathing && effects_.level("breath_of_the_nautilus") >= 0) return;  // (the nautilus's breath keeps the air as it is)
    if (under && survivalBars() && !breathing) {
        const double bonus = std::clamp(equipment().apply(Attribute::OxygenBonus, enchantmentLevel(inventory_.item(Inventory::kHead), "respiration")), 0.0, 1024.0);
        if (bonus <= 0.0 || randomFloat() < 1.0 / (bonus + 1.0)) --airSupply_;  // (LivingEntity.decreaseAirSupply)
        if (airSupply_ <= -20) {
            airSupply_ = 0;
            if (gameRuleOn("drowning_damage")) hurt(2.0f, false, true, DamageKind::Generic, "drown");  // (drowning ignores armor)
        }
        // Hud.playAirBubblePoppedSound: each bubble that goes pops, louder and higher as fewer are left
        const int air = std::max(airSupply_, 0), full = std::max((((air - 2) * 10) + kMaxAir - 1) / kMaxAir, 0), popping = (air * 10 + kMaxAir - 1) / kMaxAir;
        if (popping != full && popping != poppedBubble_) {
            poppedBubble_ = popping;
            const int gone = 10 - full;
            playWorldSound("ui.hud.bubble_pop", SoundSource::Players, 0.5f + 0.1f * static_cast<float>(std::max(0, gone - 2)), 1.0f + 0.1f * static_cast<float>(std::max(0, gone - 4)));
        }
    } else if (airSupply_ < kMaxAir) {
        airSupply_ = std::min(airSupply_ + 4, kMaxAir);
        poppedBubble_ = 0;
    }
}

void GameSession::causeExhaustion(float amount) {
    if (survivalBars() && !dead_ && !remote_) exhaustion_ += amount;
}

// The part of a game tick that is about health: the protection and the tilt run down, then FoodData.tick (read from 26.3's behaviour): what the player does tires them (exhaustion: jumping,
// sprinting, swimming, mining, hitting, being hurt), and every 4 of it takes a point of saturation, then of food. A player with a full food bar and some saturation left heals fast (a sixth of
// the saturation, up to a whole heart, every half second, which costs the saturation); one with 18 or more food heals a heart every four seconds; one with none starves, a heart every
// four seconds, down to half a heart on easy and one heart on normal (hard kills).
void GameSession::tickHealth() {
    if (invulnerableTime_ > 0) --invulnerableTime_;
    if (hurtTime_ > 0) --hurtTime_;
    if (!survivalBars() || dead_ || remote_) return;  // (on a server the health is what it says)
    if (exhaustion_ > 4.0f) {
        exhaustion_ -= 4.0f;
        if (vitals_.saturation > 0.0f) vitals_.saturation = std::max(vitals_.saturation - 1.0f, 0.0f);
        else if (difficulty_ != 0) vitals_.food = std::max(vitals_.food - 1, 0);
    }
    const bool regeneration = gameRuleOn("natural_health_regeneration");
    if (difficulty_ == 0 && regeneration) {  // Player.aiStep: Peaceful heals a point a second and feeds
        const auto tick = static_cast<long long>(playerAgeTicks_);
        if (tick % 20 == 0) {
            if (vitals_.health > 0.0f) vitals_.health = std::min(vitals_.maxHealth, vitals_.health + 1.0f);
            vitals_.saturation = std::min(20.0f, vitals_.saturation + 1.0f);
        }
        if (tick % 10 == 0) vitals_.food = std::min(20, vitals_.food + 1);
    }
    const bool isHurt = vitals_.health > 0.0f && vitals_.health < vitals_.maxHealth;
    if (regeneration && vitals_.saturation > 0.0f && isHurt && vitals_.food >= 20) {
        if (++regenTimer_ >= 10) {
            const float spent = std::min(vitals_.saturation, 6.0f);
            vitals_.health = std::min(vitals_.maxHealth, vitals_.health + spent / 6.0f);
            exhaustion_ += spent;
            regenTimer_ = 0;
        }
    } else if (regeneration && vitals_.food >= 18 && isHurt) {
        if (++regenTimer_ >= 80) {
            vitals_.health = std::min(vitals_.maxHealth, vitals_.health + 1.0f);
            exhaustion_ += 6.0f;
            regenTimer_ = 0;
        }
    } else if (vitals_.food <= 0) {
        if (++regenTimer_ >= 80) {
            if (vitals_.health > 10.0f || difficulty_ == 3 || (vitals_.health > 1.0f && difficulty_ == 2)) hurt(1.0f, true, true, DamageKind::Generic, "starve");  // (starving ignores armor)
            regenTimer_ = 0;
        }
    } else {
        regenTimer_ = 0;
    }
}

// Fire and lava: standing in a fire burns for 8 seconds (1 damage a second, 2 in soul fire), lava for 15 (4 a second); water puts it out. No flames are drawn on the
// screen yet (the burning overlay).
void GameSession::tickBurning() {
    if (remote_) {  // on a server the flames come from its word that the player burns (the entity flags), and it does the damage
        burnTicks_ = selfOnFire_ ? 20 : 0;
        return;
    }
    if (!survivalBars() || dead_) {
        burnTicks_ = 0;
        return;
    }
    const Aabb box = player_.boundingBox();
    bool inFire = false, inSoulFire = false;
    if (behaviours_) {
        for (int y = static_cast<int>(std::floor(box.minY)); y <= static_cast<int>(std::floor(box.maxY - 1.0E-7)); ++y) {
            for (int x = static_cast<int>(std::floor(box.minX)); x <= static_cast<int>(std::floor(box.maxX - 1.0E-7)); ++x) {
                for (int z = static_cast<int>(std::floor(box.minZ)); z <= static_cast<int>(std::floor(box.maxZ - 1.0E-7)); ++z) {
                    const int index = registry_->state(renderer_.level().block(x, y, z)).block;
                    if (!behaviours_->isFire(index)) continue;
                    inFire = true;
                    inSoulFire = inSoulFire || registry_->type(index).name == "soul_fire";
                }
            }
        }
    }
    const bool fireDamage = gameRuleOn("fire_damage") && effects_.level("fire_resistance") < 0;
    if (player_.isInLava()) {
        ignitePlayer(300);
        if (fireDamage) hurt(4.0f, false, false, DamageKind::Fire, "lava");
    } else if (inFire) {
        ignitePlayer(160);
        if (fireDamage) hurt(inSoulFire ? 2.0f : 1.0f, false, false, DamageKind::Fire, "inFire");
    }
    if (burnTicks_ > 0) {
        if (player_.inWater || isRainingAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.eyeY())), static_cast<int>(std::floor(player_.z)))) {
            burnTicks_ = 0;
            playWorldSound("entity.generic.extinguish_fire", SoundSource::Players, 0.7f, 1.6f + (randomFloat() - randomFloat()) * 0.4f);
        } else {
            if (burnTicks_ % 20 == 0 && fireDamage) hurt(1.0f, false, false, DamageKind::Fire);
            --burnTicks_;
        }
    }
    // MagmaBlock.stepOn: standing on magma hurts a hot floor (fire damage, so fire resistance stops it); sneaking steps carefully. The hurt's
    // cooldown makes it a point every half second or so.
    if (player_.onGround && !player_.sneaking && fireDamage && registry_->type(renderer_.level().block(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y - 0.2)), static_cast<int>(std::floor(player_.z)))).name == "magma_block") {
        const ItemStack& boots = inventory_.item(Inventory::kFeet);
        if (boots.isEmpty() || enchantmentLevel(boots, "frost_walker") == 0) hurt(1.0f, false, false, DamageKind::Fire, "hotFloor");
    }
}

// Player.aiStep: the items the player's box, grown by a block either side and half a block up and down, touches are taken once their delay is over.
void GameSession::pickUpItems() {
    for (TakenItem& t : takenItems_) ++t.age;
    std::erase_if(takenItems_, [](const TakenItem& t) { return t.age >= 3; });
    if (info_.gameType == 3 || dead_ || remote_) return;  // (on a server the server takes the items and says what is in the inventory)
    Aabb reach = player_.boundingBox();
    reach = {reach.minX - 1.0, reach.minY - 0.5, reach.minZ - 1.0, reach.maxX + 1.0, reach.maxY + 0.5, reach.maxZ + 1.0};
    for (ItemEntity& e : itemEntities_.items()) {
        if (e.pickupDelay > 0 || e.stack.isEmpty() || !e.box().intersects(reach)) continue;
        const int before = e.stack.count;
        const ItemStack whole = e.stack;
        const std::string pickedName = e.stack.type().name;
        inventory_.add(e.stack);
        const int taken = before - (e.stack.isEmpty() ? 0 : e.stack.count);
        if (taken > 0) stats_["picked_up/" + pickedName] += taken;
        if (const Mob* thrower = taken > 0 && e.thrower > 0 && mobSim_ ? mobSim_->find(e.thrower) : nullptr) mobAdvancement("thrown_item_picked_up_by_player", *thrower, pickedName, 0.0f);
        if (taken > 0) {
            takenItems_.push_back({e, 0});
            takenItems_.back().item.stack = whole;
        }
        if (taken > 0) playWorldSound("entity.item.pickup", SoundSource::Players, 0.2f, ((randomFloat() - randomFloat()) * 0.7f + 1.0f) * 2.0f);
    }
    // ExperienceOrb.playerTouch: one orb every two ticks; repairPlayerItems first (mending: a worn item in the hands or worn, picked at
    // random, gets 2 durability a point), the rest goes to the bar.
    if (takeXpDelay_ > 0) --takeXpDelay_;
    for (ExperienceOrb& o : orbs_.orbs()) {
        if (takeXpDelay_ > 0) break;
        if (o.count <= 0 || !o.box().intersects(reach)) continue;
        takeXpDelay_ = 2;
        int points = o.value;
        while (points > 0) {
            std::vector<ItemStack*> mendable;
            for (const int slot : {inventory_.selected, static_cast<int>(Inventory::kOffhand), static_cast<int>(Inventory::kFeet), static_cast<int>(Inventory::kLegs),
                                   static_cast<int>(Inventory::kChest), static_cast<int>(Inventory::kHead)}) {
                ItemStack& s = inventory_.item(slot);
                if (s.isDamaged() && enchantmentLevel(s, "mending") > 0) mendable.push_back(&s);
            }
            if (mendable.empty()) break;
            ItemStack& item = *mendable[static_cast<std::size_t>(rng_() % mendable.size())];
            const int repair = std::min(points * 2, item.damage);
            item.damage -= repair;
            points -= repair / 2;  // (ExperienceOrb.repairPlayerItems: value - repair * value / (value * 2))
        }
        addExperience(points);
        --o.count;
        playWorldSound("entity.experience_orb.pickup", SoundSource::Players, 0.1f, (randomFloat() - randomFloat()) * 0.35f + 0.9f);
    }
}

// The walk cycle and where the body faces (LivingEntity.tick and tickHeadTurn): the body turns towards where the player is going, never more than
// 75 degrees away from where the head looks.
void GameSession::wearTestItem() {
    static const char* const name = std::getenv("FALCON_TEST_WEAR");
    static bool done = false;
    if (name == nullptr || done || !ready_) return;
    done = true;
    const auto item = itemRegistry().find(name);
    if (!item || *item == Item::Air) return;
    const ItemStack stack(*item, 1);
    const EquipSlot slot = stack.type().equipSlot;
    const int index = slot == EquipSlot::Head ? Inventory::kHead : slot == EquipSlot::Chest ? Inventory::kChest : slot == EquipSlot::Legs ? Inventory::kLegs : slot == EquipSlot::Feet ? Inventory::kFeet : -1;
    if (index >= 0) inventory_.item(index) = stack;
}

bool GameSession::gliderUsable() {
    const ItemStack& chest = inventory_.item(Inventory::kChest);
    return !chest.isEmpty() && chest.type().name == "elytra" && chest.damage + 1 < chest.maxDamage();
}

// The glide as the game sees it each tick: every 20 ticks in the air the elytra lose a point (not in creative), a crash into a wall at speed hurts through armor, and a server is
// told when the wings open.
void GameSession::tickGlide() {
    if (player_.gliderDamageDue) {
        player_.gliderDamageDue = false;
        ItemStack& chest = inventory_.item(Inventory::kChest);
        if (!remote_ && !creative() && !chest.isEmpty()) chest.damage += 1;
    }
    if (const int wall = player_.takeFlyIntoWallDamage(); wall > 0 && !remote_ && survivalBars()) {
        playWorldSound(fallDamageEvent(wall), SoundSource::Players, 1.0f, 1.0f);
        hurt(static_cast<float>(wall), false, true, DamageKind::Generic, "flyIntoWall");
    }
}

void GameSession::tickBody() {
    // ElytraAnimationState.tick: the wings go toward where they are held (folded, spread by the dive, or tucked in when crouching) by three tenths a tick.
    elytraXO_ = elytraX_;
    elytraYO_ = elytraY_;
    elytraZO_ = elytraZ_;
    {
        float targetX = 0.2617994f, targetZ = -0.2617994f, targetY = 0.0f;
        if (player_.fallFlying) {
            float spread = 1.0f;
            const double length = std::sqrt(player_.vx * player_.vx + player_.vy * player_.vy + player_.vz * player_.vz);
            if (player_.vy < 0.0 && length > 0.0) spread = 1.0f - static_cast<float>(std::pow(-player_.vy / length, 1.5));
            targetX = spread * 0.34906584f + (1.0f - spread) * targetX;
            targetZ = spread * -1.5707964f + (1.0f - spread) * targetZ;
        } else if (player_.sneaking) {
            targetX = 0.6981317f;
            targetZ = -0.7853982f;
            targetY = 0.08726646f;
        }
        elytraX_ += (targetX - elytraX_) * 0.3f;
        elytraY_ += (targetY - elytraY_) * 0.3f;
        elytraZ_ += (targetZ - elytraZ_) * 0.3f;
    }
    cloak_.tick(player_.x, player_.y, player_.z, player_.x - player_.xo, player_.z - player_.zo, player_.onGround && !player_.isSwimming() && !player_.fallFlying);  // (the cape)
    swimAmountOld_ = swimAmount_;  // Player.updateSwimAmount
    swimAmount_ = player_.isVisuallySwimming() ? std::min(1.0f, swimAmount_ + 0.09f) : std::max(0.0f, swimAmount_ - 0.09f);
    const double dx = player_.x - player_.xo, dz = player_.z - player_.zo;
    walkSpeedOld_ = walkSpeed_;
    walkSpeed_ += (std::min(static_cast<float>(std::sqrt(dx * dx + dz * dz)) * 4.0f, 1.0f) - walkSpeed_) * 0.4f;
    walkPosition_ += walkSpeed_;
    const auto wrap = [](float degrees) {
        float d = std::fmod(degrees, 360.0f);
        if (d >= 180.0f) d -= 360.0f;
        if (d < -180.0f) d += 360.0f;
        return d;
    };
    bodyYawOld_ = bodyYaw_;
    float target = bodyYaw_;
    if (dx * dx + dz * dz > 0.0025000002) {
        const float heading = static_cast<float>(std::atan2(dz, dx) * 57.29577951308232) - 90.0f;
        const float away = std::abs(wrap(player_.yaw) - heading);
        target = (95.0f < away && away < 265.0f) ? heading - 180.0f : heading;  // walking backwards faces the other way round
    }
    if (hand_.swingProgress(0.0) > 0.0f) target = player_.yaw;  // an attack or a placed block faces the way the player looks
    bodyYaw_ += wrap(target - bodyYaw_) * 0.3f;
    float diff = std::clamp(wrap(player_.yaw - bodyYaw_), -75.0f, 75.0f);
    bodyYaw_ = player_.yaw - diff;
    if (diff * diff > 2500.0f) bodyYaw_ += diff * 0.2f;
}

bool GameSession::giveItem(const std::string& spec) {
    // "item", "item:count", "item:count:wear" or "item:count:wear:RRGGBB" (the colour of dyed leather or of a potion, for a look at it).
    std::vector<std::string> parts;
    for (std::size_t from = 0;;) {
        const std::size_t colon = spec.find(':', from);
        parts.push_back(spec.substr(from, colon == std::string::npos ? std::string::npos : colon - from));
        if (colon == std::string::npos) break;
        from = colon + 1;
    }
    // "ns:stone:5" starts with a namespace: join it back.
    if (parts.size() >= 2 && parts[0] == "minecraft") {
        parts[1] = "minecraft:" + parts[1];
        parts.erase(parts.begin());
    }
    const int count = parts.size() > 1 ? std::max(1, std::atoi(parts[1].c_str())) : 1;
    const int wear = parts.size() > 2 ? std::max(0, std::atoi(parts[2].c_str())) : 0;
    const auto item = itemRegistry().find(parts[0]);
    if (!item || *item == Item::Air) return false;
    ItemStack stack(*item, count);
    stack.damage = std::min(wear, std::max(0, stack.maxDamage() - 1));
    if (parts.size() > 3 && !parts[3].empty()) stack.tintColor = static_cast<int>(std::strtol(parts[3].c_str(), nullptr, 16) & 0xFFFFFF);
    const int max = stack.maxStackSize();
    while (!stack.isEmpty()) {  // as many full stacks as it takes
        ItemStack part = stack.split(std::min(stack.count, max));
        if (!inventory_.add(part)) break;
    }
    return true;
}

// ObjectiveCriteria for the player: the stat criteria (minecraft.custom:minecraft.jump -> custom/jump; deathCount, totalKillCount) add what
// the stat rose by; health, food, xp, level, air and armor are what the player has now.
void GameSession::tickCriteria() {
    const std::string me = seatName();
    for (const Objective& o : scoreboard_.objectives) {
        const std::string& c = o.criteria;
        if (c == "dummy" || c == "trigger" || c.empty()) continue;
        if (c == "health") scoreboard_.access(me, o.name) = static_cast<int>(std::ceil(vitals_.health));
        else if (c == "food") scoreboard_.access(me, o.name) = vitals_.food;
        else if (c == "level") scoreboard_.access(me, o.name) = vitals_.level;
        else if (c == "xp") {  // (Player.totalExperience: the points of the levels had, and the part of this one)
            const int l = vitals_.level;
            const double before = l <= 16 ? l * l + 6.0 * l : l <= 31 ? 2.5 * l * l - 40.5 * l + 360.0 : 4.5 * l * l - 162.5 * l + 2220.0;
            const int needed = l >= 30 ? 112 + (l - 30) * 9 : l >= 15 ? 37 + (l - 15) * 5 : 7 + l * 2;
            scoreboard_.access(me, o.name) = static_cast<int>(before + vitals_.progress * needed);
        }
        else if (c == "air") scoreboard_.access(me, o.name) = airSupply_;
        else if (c == "armor") scoreboard_.access(me, o.name) = static_cast<int>(armorPoints());
        else {
            std::string key;
            if (c == "deathCount") key = "custom/deaths";
            else if (c == "totalKillCount") key = "custom/mob_kills";
            else if (const std::size_t colon = c.find(':'); c.rfind("minecraft.", 0) == 0 && colon != std::string::npos) {
                std::string id = c.substr(colon + 1);
                if (const std::size_t dot = id.find('.'); dot != std::string::npos) id = id.substr(dot + 1);  // (minecraft.jump -> jump)
                key = c.substr(10, colon - 10) + "/" + id;
            }
            if (key.empty()) continue;
            const std::int64_t now = stats_.count(key) != 0 ? stats_.at(key) : 0;
            const auto [seen, fresh] = criteriaSeen_.try_emplace(o.name + "\n" + key, now);
            if (!fresh && now > seen->second) scoreboard_.access(me, o.name) += static_cast<int>(now - seen->second);
            seen->second = now;
        }
    }
}

// DragonEggBlock.teleport: up to a thousand tries at an empty cell within 15 across and 7 up or down; motes from the one place to the other.
bool GameSession::teleportDragonEgg(int x, int y, int z) {
    const Block egg = renderer_.level().block(x, y, z);
    if (remote_ || info_.gameType == 3 || !isBlockNamed(egg, "dragon_egg")) return false;
    const auto off = [this](int n) {
        const int first = static_cast<int>(rng_() % static_cast<unsigned>(n));
        return first - static_cast<int>(rng_() % static_cast<unsigned>(n));
    };
    for (int i = 0; i < 1000; ++i) {
        const int tx = x + off(16), ty = y + off(8), tz = z + off(16);
        if (ty < kMinY || ty >= kMaxY || !renderer_.level().isLoaded(tx, tz) || !registry_->isAir(renderer_.level().block(tx, ty, tz))) continue;
        for (int j = 0; j < 128; ++j) {
            const double part = randomFloat(), px = tx + (x - tx) * part + randomFloat(), py = ty + (y - ty) * part + randomFloat(), pz = tz + (z - tz) * part + randomFloat();
            particles_.spawn("portal", px, py, pz, (randomFloat() - 0.5f) * 0.2, (randomFloat() - 0.5f) * 0.2, (randomFloat() - 0.5f) * 0.2);
        }
        setBlock(x, y, z, Block::Air);
        setBlock(tx, ty, tz, egg);
        break;
    }
    return true;
}

// RedStoneOreBlock.interact: hit, clicked or walked on, the ore lights up (a random tick puts it out: random_ticks.cpp) with a puff of red dust.
bool GameSession::lightOre(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (remote_ || !registry_->type(b).name.ends_with("redstone_ore")) return false;
    if (registry_->get(b, "lit") == "false") setBlock(x, y, z, registry_->with(b, "lit", "true"));
    particles_.animateTick(renderer_, x, y, z);
    return true;
}

// TurtleEggBlock.destroyEgg: one egg of those the player stands on breaks, one time in `chance` (not while sneaking: isSteppingCarefully).
void GameSession::crackTurtleEgg(int chance) {
    if (remote_ || info_.gameType == 3 || player_.sneaking || std::uniform_int_distribution<int>(0, chance - 1)(rng_) != 0) return;  // (a server breaks its own: ours broken alone, the player sank into it and was pulled back)
    const int ex = static_cast<int>(std::floor(player_.x)), ey = static_cast<int>(std::floor(player_.y)), ez = static_cast<int>(std::floor(player_.z));
    const Block egg = renderer_.level().block(ex, ey, ez);
    if (registry_->type(egg).name != "turtle_egg") return;
    const int eggs = std::atoi(std::string(registry_->get(egg, "eggs")).c_str());
    setBlock(ex, ey, ez, eggs <= 1 ? registry_->find("air").value_or(Block::Air) : registry_->with(egg, "eggs", std::to_string(eggs - 1)));
    const std::array<double, 3> at = {ex + 0.5, static_cast<double>(ey), ez + 0.5};
    playWorldSound("entity.turtle.egg_break", SoundSource::Blocks, 0.7f, 0.9f + randomFloat() * 0.2f, &at);
}

}  // namespace falcon
