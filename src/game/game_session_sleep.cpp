// GameSession: sleeping in a bed (BedBlock.use, ServerPlayer.startSleepInBed, ServerLevel's sleep skip) and the bed as the respawn point.
#include "falcon/game/game_session.hpp"
#include "falcon/game/respawn_anchor.hpp"
#include "game_session_internal.hpp"

#include <cmath>

namespace falcon {

namespace {
std::array<int, 2> facingStep(std::string_view facing) {
    if (facing == "north") return {0, -1};
    if (facing == "south") return {0, 1};
    if (facing == "west") return {-1, 0};
    return {1, 0};
}
}  // namespace

// The head of the bed at (x, y, z) (a bed's foot points to its head along its facing); nullopt if it is not a bed.
std::optional<std::array<int, 3>> GameSession::bedHead(int x, int y, int z) const {
    const Block b = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(b).name;
    if (name.size() < 4 || name.compare(name.size() - 4, 4, "_bed") != 0) return std::nullopt;
    if (std::string(registry_->get(b, "part")) == "head") return std::array<int, 3>{x, y, z};
    const auto step = facingStep(registry_->get(b, "facing"));
    return std::array<int, 3>{x + step[0], y, z + step[1]};
}

// BedBlock.use and ServerPlayer.startSleepInBed: not in the Overworld the bed blows up (5, with fire); with a villager in it that is turned out; too far (3 blocks across, 2 up or
// down from the head) it says so; else it becomes the respawn point, and then, at night or in a thunderstorm with no monster within 8
// blocks (5 up and down), the player lies down. True when the click was the bed's.
bool GameSession::useBed(int x, int y, int z) {
    const auto head = bedHead(x, y, z);
    if (!head) return false;
    const auto& [hx, hy, hz] = *head;
    const auto text = [this](const std::string& key) { return services_.language.get(key); };
    const bool straw = registry_->type(renderer_.level().block(hx, hy, hz)).name == "straw_bed";  // (straw_bed_rule: no respawn point; it falls apart)
    if (straw && rules().bedExplodes) {
        breakStrawBed(*head);
        return true;
    }
    if (rules().bedExplodes) {  // BedBlock: the bed is removed and goes off (BedRule explodes)
        const Block b = renderer_.level().block(hx, hy, hz);
        const auto step = facingStep(registry_->get(b, "facing"));
        setBlock(hx, hy, hz, Block::Air);
        setBlock(hx - step[0], hy, hz - step[1], Block::Air);
        if (physics_) physics_->explode(hx + 0.5, hy + 0.5, hz + 0.5, 5.0f);
        return true;
    }
    if (const Block b = renderer_.level().block(hx, hy, hz); registry_->get(b, "occupied") == "true") {
        // AbstractBedBlock.useWithoutItem: a click turns the villager out, no more; with none in it the bed is somebody else's.
        if (!mobSim_ || !mobSim_->wakeVillagerIn(*head)) {
            // (its sleeper died in it or is gone, which vanilla frees it for: nobody else sleeps in a world of one's own)
            setBlock(hx, hy, hz, registry_->with(b, "occupied", "false"));
            setActionBar(text("block.minecraft.bed.occupied"));
        }
        return true;
    }
    if (!creative() && (std::abs(player_.x - (hx + 0.5)) > 3.5 || std::abs(player_.z - (hz + 0.5)) > 3.5 || std::abs(player_.y - hy) > 2.5)) {
        setActionBar(text("block.minecraft.bed.too_far_away"));
        return true;
    }
    if (!rules().canSleep) {
        setActionBar(text("block.minecraft.bed.no_sleep"));
        return true;
    }
    if (!straw && dimension_ == 0) {  // (ponytail: the respawn point is kept without its dimension, so only the Overworld's beds set one)
        if (!bedSpawn_ || *bedSpawn_ != *head) addChatMessage(text("block.minecraft.set_spawn"));
        bedSpawn_ = *head;
        anchorSpawn_ = false;
    }
    const float dark = (timeline_ ? timeline_->darkSteps(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_)).darkSteps);
    if (dark < 4.0f && !weather_.thundering) {  // Level.isBrightOutside
        setActionBar(text("block.minecraft.bed.no_sleep"));
        return true;
    }
    if (!creative() && mobSim_) {
        for (const Mob& m : mobSim_->mobs()) {
            if (m.dead() || m.species->kind != MobKind::Hostile) continue;
            if (std::abs(m.x - (hx + 0.5)) <= 8.5 && std::abs(m.y - hy) <= 5.0 && std::abs(m.z - (hz + 0.5)) <= 8.5) {
                setActionBar(text("block.minecraft.bed.not_safe"));
                return true;
            }
        }
    }
    sleepTicks_ = 0;
    sleepBed_ = *head;
    advancementEvent("slept_in_bed");
    addStat(straw ? "custom/sleep_in_straw_bed" : "custom/sleep_in_bed");
    ticksSinceRest_ = 0;  // (the rest the phantoms count from)
    player_.setPosition(hx + 0.5, hy + kSleepFeet, hz + 0.5);
    player_.vx = player_.vy = player_.vz = 0.0;
    return true;
}

// RespawnAnchorBlock: glowstone charges it; charged, it is the respawn point in the Nether, and blows up (5) anywhere else, leaving the
// blocks alone when water is at it. (A dispenser charges one too: dispenseFrom.)
bool GameSession::useRespawnAnchor(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "respawn_anchor") return false;
    const int charges = std::atoi(std::string(registry_->get(b, "charges")).c_str());
    ItemStack& held = inventory_.selectedItem();
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    switch (respawnAnchorUse(charges, !held.isEmpty() && held.type().name == "glowstone", rules().anchorWorks)) {
        case AnchorUse::Pass: return false;
        case AnchorUse::Charge:
            setBlock(x, y, z, registry_->with(b, "charges", std::to_string(charges + 1)));
            playWorldSound("block.respawn_anchor.charge", SoundSource::Blocks, 1.0f, 1.0f, &where);
            if (!creative()) {
                held.shrink(1);
                if (held.isEmpty()) held = ItemStack();
            }
            break;
        case AnchorUse::SetSpawn: {
            if (dimension_ != 1) break;  // (ponytail: an anchor's respawn point is the Nether's; a pack dimension's sets none)
            const std::array<int, 3> at = {x, y, z};
            if (anchorSpawn_ && bedSpawn_ && *bedSpawn_ == at) break;
            bedSpawn_ = at;
            anchorSpawn_ = true;
            addChatMessage(services_.language.get("block.minecraft.set_spawn"));
            playWorldSound("block.respawn_anchor.set_spawn", SoundSource::Blocks, 1.0f, 1.0f, &where);
            break;
        }
        case AnchorUse::Explode: {
            bool wet = false;
            for (const auto& d : {std::array<int, 3>{1, 0, 0}, {-1, 0, 0}, {0, 0, 1}, {0, 0, -1}, {0, 1, 0}}) {
                wet = wet || registry_->type(renderer_.level().block(x + d[0], y + d[1], z + d[2])).name == "water";
            }
            setBlock(x, y, z, Block::Air);
            if (physics_) physics_->explode(x + 0.5, y + 0.5, z + 0.5, 5.0f, !wet);
            break;
        }
    }
    return true;
}

// The end of a respawn at an anchor (ServerPlayer.findRespawnPositionAndUseSpawnBlock): if it is still there and charged, one charge
// goes and the player is beside it; else it is the world spawn, with the word about it.
void GameSession::tickAnchorRespawn() {
    if (!anchorDue_ || !ready_ || !bedSpawn_) return;
    const auto [x, y, z] = *bedSpawn_;
    const Level& level = renderer_.level();
    if (dimension_ == 1 && !level.isLoaded(x, z)) return;
    anchorDue_ = false;
    const Block b = level.block(x, y, z);
    const int charges = dimension_ == 1 && registry_->type(b).name == "respawn_anchor" ? std::atoi(std::string(registry_->get(b, "charges")).c_str()) : 0;
    if (charges <= 0) {
        addChatMessage(services_.language.get("block.minecraft.spawn.not_valid"));
        bedSpawn_.reset();
        anchorSpawn_ = false;
        const std::array<double, 3> home = worldSpawn();
        player_.setPosition(home[0], home[1], home[2]);
        if (dimension_ != 0) travelTo(0, home[0], home[1], home[2], false);
        else spreadFromSpawn(), holdForLoading();
        return;
    }
    if (!anchorFree_) setBlock(x, y, z, registry_->with(b, "charges", std::to_string(charges - 1)));
    const std::array<double, 3> where = {x + 0.5, y + 0.5, z + 0.5};
    if (!anchorFree_) playWorldSound("block.respawn_anchor.deplete", SoundSource::Blocks, 1.0f, 1.0f, &where);
    // RespawnAnchorBlock.findStandUpPosition, simplified: the first place round it with two free blocks over a floor; else on top.
    std::array<double, 3> at = {x + 0.5, y + 1.0, z + 0.5};
    const auto free = [&](int bx, int by, int bz) {
        const Block c = level.block(bx, by, bz);
        return !registry_->state(c).has(kStateFullCollision) && registry_->type(c).name != "lava" && registry_->type(c).name != "fire";
    };
    bool found = false;
    for (const int dy : {0, -1, 1}) {
        for (int dz = -1; dz <= 1 && !found; ++dz) {
            for (int dx = -1; dx <= 1 && !found; ++dx) {
                if ((dx != 0 || dz != 0) && free(x + dx, y + dy, z + dz) && free(x + dx, y + dy + 1, z + dz) &&
                    registry_->state(level.block(x + dx, y + dy - 1, z + dz)).has(kStateFullCollision)) {
                    at = {x + dx + 0.5, static_cast<double>(y + dy), z + dz + 0.5};
                    found = true;
                }
            }
        }
        if (found) break;
    }
    player_.setPosition(at[0], at[1], at[2]);
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
}

// Each tick in bed: lying still; after 100 ticks the night is skipped to the next morning (with advance_time) and the rain stops (with
// advance_weather), and the player gets up. Sneaking, being hurt or the bed going wakes them sooner.
// (The sleep screen's Leave Bed button and Escape wake them too: leaveBed.)
void GameSession::tickSleep(bool leave) {
    player_.setPosition(sleepBed_[0] + 0.5, sleepBed_[1] + kSleepFeet, sleepBed_[2] + 0.5);
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    if (leave || hurtTime_ > 0 || dead_ || !bedHead(sleepBed_[0], sleepBed_[1], sleepBed_[2])) {
        wakeUp();
        return;
    }
    if (++sleepTicks_ < 100) return;
    if (std::atoi(gameRuleValue("players_sleeping_percentage").c_str()) > 100) {  // (more than everyone: the night is never skipped)
        sleepTicks_ = 100;
        return;
    }
    if (gameRuleOn("advance_time")) dayTime_ = dayTime_ + 24000 - dayTime_ % 24000;
    if (gameRuleOn("advance_weather") && (weather_.raining || weather_.thundering)) weather_.set(0, 0, false, false);
    if (mobSim_ && !remote_) mobSim_->morningGifts(renderer_.level());
    eachPlayer([this] { if (sleepTicks_ >= 0) wakeUp(); });  // (both: the other would sleep through the next day as well)
}

// StrawBedBlock.destroyBed: both halves go, with no item.
void GameSession::breakStrawBed(const std::array<int, 3>& head) {
    const auto step = facingStep(registry_->get(renderer_.level().block(head[0], head[1], head[2]), "facing"));
    const std::array<double, 3> at = {head[0] + 0.5, head[1] + 0.5, head[2] + 0.5};
    playWorldSound("block.straw_bed.break_leave", SoundSource::Blocks, 1.0f, 1.0f, &at);
    setBlock(head[0], head[1], head[2], Block::Air);
    setBlock(head[0] - step[0], head[1], head[2] - step[1], Block::Air);
}

void GameSession::wakeUp() {
    sleepTicks_ = -1;
    const auto stand = standUpBeside(sleepBed_);
    player_.setPosition(stand[0], stand[1], stand[2]);
    if (!remote_ && registry_->type(renderer_.level().block(sleepBed_[0], sleepBed_[1], sleepBed_[2])).name == "straw_bed") breakStrawBed(sleepBed_);
}

// BedBlock.findStandUpPosition, simplified: the first place round the head, then round the foot, with two free blocks over something
// to stand on; else on top of the bed.
std::array<double, 3> GameSession::standUpBeside(const std::array<int, 3>& head) const {
    const Level& level = renderer_.level();
    const Block b = level.block(head[0], head[1], head[2]);
    const auto step = facingStep(registry_->get(b, "facing"));
    const std::array<std::array<int, 3>, 2> parts = {head, std::array<int, 3>{head[0] - step[0], head[1], head[2] - step[1]}};
    for (const auto& p : parts) {
        for (int dz = -1; dz <= 1; ++dz) {
            for (int dx = -1; dx <= 1; ++dx) {
                for (int dy = 0; dy <= 1; ++dy) {
                    const int x = p[0] + dx, y = p[1] + dy, z = p[2] + dz;
                    const auto free = [&](int yy) { return !registry_->state(level.block(x, yy, z)).has(kStateFullCollision) && !registry_->type(level.block(x, yy, z)).name.ends_with("_bed"); };
                    if (free(y) && free(y + 1) && !registry_->isAir(level.block(x, y - 1, z))) return {x + 0.5, static_cast<double>(y), z + 0.5};
                }
            }
        }
    }
    return {head[0] + 0.5, head[1] + 0.5625, head[2] + 0.5};
}

// SleepOverlay (Gui.renderSleepOverlay): the screen darkens over the first 100 ticks in bed.
void GameSession::drawSleepOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    if (sleepTicks_ < 0) return;
    float f = std::min(1.0f, (static_cast<float>(sleepTicks_) + static_cast<float>(partialTick_)) / 100.0f);
    if (f > 1.0f) f = 1.0f - (f - 1.0f) / 10.0f;
    const std::uint32_t alpha = static_cast<std::uint32_t>(f * 204.0f);  // (0.8 of black at most, as the game's)
    g.fill(0, 0, guiWidth, guiHeight, (alpha << 24) | 0x101020u);
}

}  // namespace falcon
