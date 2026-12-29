// GameSession: the fight in the End. The first time the player arrives the Ender Dragon is there, with an end crystal on top of each of the ten pillars; the crystals heal it; when it is
// dead the exit portal opens at the middle of the island, with the dragon egg above it. (EnderDragonFight, in a simpler form: the phases of the dragon are in world/mob.cpp.)
#include "falcon/platform/second_screen.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/util/log.hpp"

#include "falcon/render/hand_renderer.hpp"
#include "falcon/world/nether_decoration.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace falcon {
namespace {

const Mob* findDragon(const Mobs& mobs) {
    for (const Mob& m : mobs.mobs()) {
        if (std::string(m.species->id) == "ender_dragon") return &m;
    }
    return nullptr;
}

}  // namespace

bool GameSession::dragonBarFog() const {
    if (remote_) return std::any_of(bossbars_.begin(), bossbars_.end(), [](const CustomBossbar& b) { return (b.flags & 4) != 0; });
    if (!mobSim_ || dimension_ != 2) return false;
    const Mob* dragon = findDragon(*mobSim_);
    return dragon != nullptr && !dragon->dead();
}

const Mob* GameSession::witherNear() const {
    if (!mobSim_ || remote_) return nullptr;
    const Mob* found = nullptr;
    for (const Mob& m : mobSim_->mobs()) {
        if (!m.dead() && std::string_view(m.species->id) == "wither" && std::abs(m.x - player_.x) < 64.0 && std::abs(m.z - player_.z) < 64.0) found = &m;
    }
    return found;
}

// BossHealthOverlay.tick: a bar that darkens the world (a Wither's) does so over 20 ticks, and it passes in 80.
void GameSession::tickBossDark() {
    const bool dark = remote_ ? std::any_of(bossbars_.begin(), bossbars_.end(), [](const CustomBossbar& b) { return (b.flags & 1) != 0; }) : witherNear() != nullptr;
    bossDarkO_ = bossDark_;
    bossDark_ = dark ? std::min(1.0f, bossDark_ + 0.05f) : std::max(0.0f, bossDark_ - 0.0125f);
}

void GameSession::startDragonFight() {
    if (!mobSim_ || dragonStarted_ || dragonDead_ || dimension_ != 2) return;
    dragonStarted_ = true;
    const auto& game = dims_[2].game;
    const bool theirs = game && !game->packed("region", 0, 0).empty();  // (the game has been here: its crystals and its dragon are in its files)
    const GameEntityContext who = entityContext();
    for (int cx = -12; theirs && cx < 12; ++cx)
        for (int cz = -12; cz < 12; ++cz) {
            GameEntities there;
            takeOverEntities(game->entities(cx, cz), who, there);
            takeOverGameEntities({cx, cz}, std::move(there));
        }
    if (findDragon(*mobSim_) != nullptr) return;  // (it was saved with the End: it is there already)
    if (Mob* dragon = mobSim_->spawn("ender_dragon", 0.5, 96.0, 0.5, true)) dragon->yaw = dragon->yawo = 180.0f;
    if (theirs) return;
    for (const EndSpike& spike : endSpikes(info_.seed)) mobSim_->spawn("end_crystal", spike.centerX + 0.5, static_cast<double>(spike.height) + 1.0, spike.centerZ + 0.5, true);
    falcon::log::line("the Ender Dragon and its ten crystals are in the End\n");
}

// EndPodiumFeature: the bedrock dish of the exit portal at the middle of the island, a column of bedrock with torches, and (once the dragon is dead) the portal in the dish. The geometry
// and the frame's y are in makeEndExitPortal (world/nether_decoration.cpp), so a frame that is already there is lit where it is.
void GameSession::makeExitPortal(bool active) {
    portalEdit_ = true;
    exitPortalY_ = makeEndExitPortal(*registry_, [this](int x, int y, int z) { return renderer_.level().block(x, y, z); },
                                     [this](int x, int y, int z, Block block) { setBlock(x, y, z, block); }, active, dragonGatewaysUsed_ == 0);
    portalEdit_ = false;
}

void GameSession::tickDragonFight() {
    if (!mobSim_ || dimension_ != 2 || (!dragonStarted_ && !dragonDead_)) return;
    tickPendingGateway();  // (a death's gateway whose chunks were not in yet, or one broken and due again on the way back in)
    // EnderDragonFight: the exit portal's bedrock frame is there, unlit, from the start, and lit once the dragon is dead. It stands in four
    // chunks: made (or made whole, or lit) when all four are in, as a block put where nothing is loaded is lost.
    const Level& level = renderer_.level();
    const auto checkExitPortal = [&] {
        if (exitFrameChecked_ || !level.isLoaded(-4, -4) || !level.isLoaded(3, -4) || !level.isLoaded(-4, 3) || !level.isLoaded(3, 3)) return;
        exitFrameChecked_ = true;
        const auto at = [&](int x, int y, int z) { return level.block(x, y, z); };
        exitPortalY_ = findEndExitPortal(*registry_, at);
        if (!endExitPortalWhole(*registry_, at, exitPortalY_, dragonDead_)) makeExitPortal(dragonDead_);
    };
    const bool checked = exitFrameChecked_;
    checkExitPortal();
    rebuildPendingSpikes();
    if (dragonDead_) {
        if (!checked && exitFrameChecked_) tryRespawnDragon();  // (arriving with the crystals already there)
        tickDragonRespawn();
        return;
    }
    if (findDragon(*mobSim_) == nullptr) {  // it is gone: the fight is won (the death roar and the rising were the dragon's own, in tickDragonDying)
        dragonDead_ = true;
        exitFrameChecked_ = false;
        checkExitPortal();
        ++dragonGatewaysUsed_;  // the gateway of this death: the next spot of the seed's shuffled ring (EnderDragonFight.killDragon)
        pendingGatewayPos_ = endGatewayRingPos(info_.seed, dragonGatewaysUsed_);
        pendingGateway_ = true;  // (looked at again once its chunks are in: one that was being made just now has missed it)
        placeGatewayAt(pendingGatewayPos_[0], pendingGatewayPos_[1], pendingGatewayPos_[2]);
        advancementEvent("player_killed_entity", "ender_dragon");
        addStat("custom/mob_kills");
        addStat("killed/ender_dragon");
        falcon::log::line("the Ender Dragon is dead: the exit portal is open, a gateway is due at %d %d %d\n", pendingGatewayPos_[0], pendingGatewayPos_[1], pendingGatewayPos_[2]);
    }
}

bool GameSession::placeEndCrystal(const BlockHit& hit) {
    if (!mobSim_) return false;
    const Level& level = renderer_.level();
    const Block base = level.block(hit.x, hit.y, hit.z);
    if (!isBlockNamed(base, "obsidian") && !isBlockNamed(base, "bedrock")) return false;
    if (!registry_->isAir(level.block(hit.x, hit.y + 1, hit.z))) return false;
    const Aabb room = {static_cast<double>(hit.x), hit.y + 1.0, static_cast<double>(hit.z), hit.x + 1.0, hit.y + 3.0, hit.z + 1.0};
    if (player_.boundingBox().intersects(room) || mobSim_->occupied(room)) return false;
    // ponytail: a crystal a player puts down is drawn with the bedrock-pillar base too (the game's has none)
    if (mobSim_->spawn("end_crystal", hit.x + 0.5, hit.y + 1.0, hit.z + 0.5, true) == nullptr) return false;
    if (!creative()) {
        ItemStack& held = inventory_.selectedItem();
        held.shrink(1);
        if (held.isEmpty()) held = ItemStack();
    }
    swingArm();
    tryRespawnDragon();
    return true;
}

// EnderDragonFight.tryRespawn: with the dragon dead and a crystal three blocks out on each side of the exit portal, the portal goes out
// and the respawn starts.
void GameSession::tryRespawnDragon() {
    if (!mobSim_ || dimension_ != 2 || !dragonDead_ || dragonRespawn_ || exitPortalY_ <= 0) return;
    DragonRespawn respawn;
    constexpr int kSides[4][2] = {{0, -3}, {0, 3}, {-3, 0}, {3, 0}};
    for (std::size_t i = 0; i < 4; ++i) {
        const Aabb cell = {static_cast<double>(kSides[i][0]), exitPortalY_ + 1.0, static_cast<double>(kSides[i][1]), kSides[i][0] + 1.0, exitPortalY_ + 2.0, kSides[i][1] + 1.0};
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead() && std::string_view(m.species->id) == "end_crystal" && m.box().intersects(cell)) respawn.crystals[i] = m.id;
        }
        if (respawn.crystals[i] == 0) return;
    }
    makeExitPortal(false);
    dragonRespawn_ = respawn;
    falcon::log::line("four crystals on the exit portal: the Ender Dragon is coming back\n");
}

void GameSession::tickDragonRespawn() {
    if (!dragonRespawn_) return;
    const auto unshield = [this] {
        for (const Mob& m : mobSim_->mobs()) {
            if (Mob* c = m.shielded ? mobSim_->find(m.id) : nullptr) c->shielded = false;
        }
    };
    for (const int id : dragonRespawn_->crystals) {
        const Mob* c = mobSim_->find(id);
        if (c != nullptr && !c->dead()) continue;
        unshield();  // one of the four was broken: it is off, and the portal is lit again
        dragonRespawn_.reset();
        makeExitPortal(true);
        return;
    }
    const DragonRespawnStep step = dragonRespawn_->clock.tick();
    const std::array<EndSpike, 10> spikes = endSpikes(info_.seed);
    if (step.beam == -1) dragonRespawn_->beam = std::array<double, 3>{0.0, 128.0, 0.0};
    if (step.beam >= 0) {
        const EndSpike& s = spikes[static_cast<std::size_t>(step.beam)];
        dragonRespawn_->beam = std::array<double, 3>{static_cast<double>(s.centerX), s.height + 1.0, static_cast<double>(s.centerZ)};
    }
    if (step.rebuild >= 0) {
        const EndSpike& s = spikes[static_cast<std::size_t>(step.rebuild)];
        // Its blocks wait for its chunks where they are not in; its crystal is there at once, and counts and heals.
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead() && std::string_view(m.species->id) == "end_crystal" && std::abs(m.x - s.centerX - 0.5) < 1.0 && std::abs(m.z - s.centerZ - 0.5) < 1.0) mobSim_->discard(m.id);
        }
        pendingSpikes_ |= 1u << step.rebuild;
        rebuildPendingSpikes(step.rebuild);
        if (Mob* crystal = mobSim_->spawn("end_crystal", s.centerX + 0.5, s.height + 1.0, s.centerZ + 0.5, true)) crystal->shielded = true;
    }
    if (step.growl) {
        const std::array<double, 3> at = {0.5, 128.5, 0.5};
        playWorldSound("entity.ender_dragon.growl", SoundSource::Hostile, 64.0f, 0.8f + randomFloat() * 0.3f, &at);
    }
    if (!step.done) return;
    unshield();
    for (const int id : dragonRespawn_->crystals) {  // the four blow up (their blocks stay)
        if (const Mob* c = mobSim_->find(id)) {
            if (physics_) physics_->explode(c->x, c->y, c->z, 6.0f, false, false);
            mobSim_->discard(id);
        }
    }
    dragonRespawn_.reset();
    dragonDead_ = false;
    falcon::log::line("the Ender Dragon is back\n");
    advancementEvent("summoned_entity", "ender_dragon");
    if (Mob* dragon = mobSim_->spawn("ender_dragon", 0.0, 128.0, 0.0, true)) dragon->respawned = true, dragon->yaw = dragon->yawo = randomFloat() * 360.0f;
}

// DragonRespawnStage.SUMMONING_PILLARS at the end of a beam: the space round the top is cleared, it blows up, and the pillar is made
// again (the game's end_spike feature) with a crystal that nothing hurts until the dragon is there.
void GameSession::rebuildPendingSpikes(int now) {
    if (pendingSpikes_ == 0 || !mobSim_) return;
    const auto pipeline = dims_[static_cast<std::size_t>(dimension_)].pipeline;
    if (!pipeline) return;
    const Level& level = renderer_.level();
    const std::array<EndSpike, 10> spikes = endSpikes(info_.seed);
    for (std::size_t i = 0; i < spikes.size(); ++i) {
        const EndSpike& s = spikes[i];
        const int x = s.centerX, z = s.centerZ, h = s.height;
        if ((pendingSpikes_ & (1u << i)) == 0 || !level.isLoaded(x - 10, z - 10) || !level.isLoaded(x + 10, z - 10) || !level.isLoaded(x - 10, z + 10) || !level.isLoaded(x + 10, z + 10)) continue;
        pendingSpikes_ &= ~(1u << i);
        falcon::log::line("end pillar %d is built again%s\n", static_cast<int>(i), static_cast<int>(i) == now ? "" : ", now that its chunks are in");
        portalEdit_ = true;
        renderer_.beginBatch();
        for (int y = h - 10; y <= h + 10; ++y) {
            for (int dz = -10; dz <= 10; ++dz) {
                for (int dx = -10; dx <= 10; ++dx) {
                    if (!registry_->isAir(level.block(x + dx, y, z + dz))) setBlock(x + dx, y, z + dz, Block::Air);
                }
            }
        }
        if (physics_ && static_cast<int>(i) == now) physics_->explode(x + 0.5, h, z + 0.5, 5.0f, true, false);
        const WorldPipeline::ChunkReader read = [this](int cx, int cz) -> const Chunk* { return renderer_.level().chunk({cx, cz}); };
        std::vector<DecorationRegion::Write> writes;
        if (pipeline->placeFeatures(x, z, {{"minecraft:end_spike", x, h, z}}, {}, read, writes) != 0) {
            for (const DecorationRegion::Write& w : writes) {
                if (level.block(w.x, w.y, w.z) != w.block) setBlock(w.x, w.y, w.z, w.block);
            }
        }
        renderer_.endBatch();
        portalEdit_ = false;
    }
}

// EndGatewayFeature.place: the gateway between two bedrock caps, in a box of air, and the sound it is made with (the game's level event
// 3000; Falcon has no explosion particle, so the sound stands for the burst).
void GameSession::placeGatewayAt(int x, int y, int z) {
    const std::optional<Block> bedrock = registry_->find("bedrock"), gateway = registry_->find("end_gateway");
    if (!bedrock || !gateway) return;
    portalEdit_ = true;
    const auto& edits = dims_[static_cast<std::size_t>(dimension_)].edits;
    for (int pz = z - 1; pz <= z + 1; ++pz) {
        for (int py = y - 2; py <= y + 2; ++py) {
            for (int px = x - 1; px <= x + 1; ++px) {
                const bool onX = px == x, onY = py == y, onZ = pz == z, cap = std::abs(py - y) == 2;
                Block s = Block::Air;
                if (onX && onY && onZ) s = *gateway;
                else if (!onY && ((cap && onX && onZ) || (!cap && (onX || onZ)))) s = *bedrock;
                if (renderer_.level().isLoaded(px, pz)) setBlock(px, py, pz, s);
                else if (edits) edits->set(px, py, pz, s);  // (its chunk comes with it)
            }
        }
    }
    portalEdit_ = false;
    gatewayBeams_.push_back({{x, y, z}, gameTime_, true});
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    particles_.explosion(at[0], at[1], at[2], true);  // (level event 3000)
    playWorldSound("block.end_gateway.spawn", SoundSource::Blocks, 1.0f, 0.7f, &at);
}

// The dragon's gateway is made once the chunks of its 3 x 3 footprint are in (the game queues it the same way, EnderDragonFight's
// pending gateways); a broken one is made again the same way, from the save.
void GameSession::tickPendingGateway() {
    if (!pendingGateway_) return;
    const int x = pendingGatewayPos_[0], z = pendingGatewayPos_[2];
    const Level& level = renderer_.level();
    if (!level.isLoaded(x - 1, z - 1) || !level.isLoaded(x + 1, z - 1) || !level.isLoaded(x - 1, z + 1) || !level.isLoaded(x + 1, z + 1)) return;
    pendingGateway_ = false;
    if (isBlockNamed(level.block(x, pendingGatewayPos_[1], z), "end_gateway")) return;  // (it is there already)
    placeGatewayAt(x, pendingGatewayPos_[1], z);
}

// The dragon's health bar at the top of the screen (BossHealthOverlay): its name over a strip of 182 pixels, pink, filled as far as its health.
// (and the Wither's, purple, while one is within 64 blocks: WitherBoss.bossEvent)
int styledWidth(const GuiGraphics& g, const StyledText& text);  // (game_session_remote.cpp)
void drawStyled(GuiGraphics& g, const StyledText& text, float x, float y, std::uint32_t defaultRgb, bool shadow, std::uint32_t alpha);

// BossHealthOverlay.drawBar: the background, the progress cut to the value, and a notched style's overlay of each, under the name.
void GameSession::drawOneBossBar(GuiGraphics& g, int guiWidth, int y, const std::string& name, const std::string& color, const std::string& style, float progress) {
    const int x = (guiWidth - 182) / 2;
    const StyledText text = parseLegacyFormatting(name);
    drawStyled(g, text, static_cast<float>((guiWidth - styledWidth(g, text)) / 2), static_cast<float>(y - 9), 0xFFFFFF, true, 0xFF000000u);
    g.blitSprite("boss_bar/" + color + "_background", x, y, 182, 5);
    if (style != "progress") g.blitSprite("boss_bar/" + style + "_background", x, y, 182, 5);
    const int filled = static_cast<int>(std::lround(182.0f * std::clamp(progress, 0.0f, 1.0f)));
    if (filled > 0) {
        g.pushScissor(x, y, x + filled, y + 5);
        g.blitSprite("boss_bar/" + color + "_progress", x, y, 182, 5);
        if (style != "progress") g.blitSprite("boss_bar/" + style + "_progress", x, y, 182, 5);
        g.popScissor();
    }
}

void GameSession::drawBossBar(GuiGraphics& g, int guiWidth, int) {
    const int first = secondScreen.there() ? underBars() + 10 : 12;  // (under the hearts there)
    int y = first;
    for (const CustomBossbar& b : bossbars_) {  // (the custom bars the player is shown, 19 apart)
        if (!b.visible || !b.player) continue;
        drawOneBossBar(g, guiWidth, y, b.name, b.color, b.style, b.max > 0 ? static_cast<float>(b.value) / static_cast<float>(b.max) : 0.0f);
        y += 19;
    }
    if (!mobSim_) return;
    if (y == first && drawRaidBar(g, guiWidth, y)) return;
    const Mob* boss = dimension_ == 2 ? findDragon(*mobSim_) : nullptr;
    if (boss == nullptr || boss->dead()) {
        boss = witherNear();
    }
    if (boss == nullptr) return;
    const bool wither = std::string_view(boss->species->id) == "wither";
    drawOneBossBar(g, guiWidth, y, services_.language.get(wither ? "entity.minecraft.wither" : "entity.minecraft.ender_dragon"), wither ? "purple" : "pink", "progress",
                   boss->health / boss->species->health);
}

// WitherSkullBlock.checkSpawn: a wither skeleton skull put down that completes the T of soul sand or soul soil (three across, one below
// the middle, the corners under the arms empty) with three skulls on top, along either axis: the blocks go and the Wither is made at the
// foot of the T, charging for 220 ticks.
bool GameSession::checkWitherBuilt(int x, int y, int z, bool only) {
    if (!mobSim_ || remote_ || difficulty_ == 0) return false;
    const auto name = [&](int bx, int by, int bz) -> const std::string& { return registry_->type(renderer_.level().block(bx, by, bz)).name; };
    const auto skull = [&](int bx, int by, int bz) { return (only && bx == x && by == y && bz == z) || name(bx, by, bz) == "wither_skeleton_skull" || name(bx, by, bz) == "wither_skeleton_wall_skull"; };
    const auto soul = [&](int bx, int by, int bz) { return name(bx, by, bz) == "soul_sand" || name(bx, by, bz) == "soul_soil"; };
    for (int axis = 0; axis < 2; ++axis) {
        const int ax = axis == 0 ? 1 : 0, az = axis == 0 ? 0 : 1;
        for (int k = -1; k <= 1; ++k) {
            const int cx = x - k * ax, cz = z - k * az;
            bool ok = true;
            for (int i = -1; i <= 1 && ok; ++i) ok = skull(cx + i * ax, y, cz + i * az) && soul(cx + i * ax, y - 1, cz + i * az);
            ok = ok && soul(cx, y - 2, cz) && registry_->isAir(renderer_.level().block(cx - ax, y - 2, cz - az)) && registry_->isAir(renderer_.level().block(cx + ax, y - 2, cz + az));
            if (!ok) continue;
            if (only) return true;
            for (int i = -1; i <= 1; ++i) {
                setBlock(cx + i * ax, y, cz + i * az, Block::Air);
                setBlock(cx + i * ax, y - 1, cz + i * az, Block::Air);
            }
            setBlock(cx, y - 2, cz, Block::Air);
            advancementEvent("summoned_entity", "wither");
            if (Mob* w = mobSim_->spawn("wither", cx + 0.5, y - 2 + 0.55, cz + 0.5, true)) {
                w->bossInvul = 220;
                w->health = w->species->health / 3.0f;
                w->yaw = w->yawo = axis == 0 ? 0.0f : 90.0f;
            }
            globalSound("entity.wither.spawn", SoundSource::Hostile, 1.0f, {cx + 0.5, static_cast<double>(y), cz + 0.5});
            return true;
        }
    }
    return false;
}

// CarvedPumpkinBlock.trySpawnGolem: a carved pumpkin or jack o'lantern put on two snow blocks makes a snow golem; on a T of iron blocks
// (three across under it, one below the middle, the cells under the arms not solid: the pattern's '~' is air), along either axis, an
// iron golem (player-made: it never turns on its maker unprovoked). The blocks go; the golem stands where the bottom block was.
bool GameSession::checkGolemBuilt(int x, int y, int z, bool only) {
    if (!mobSim_ || remote_) return false;
    const auto name = [&](int bx, int by, int bz) -> const std::string& { return registry_->type(renderer_.level().block(bx, by, bz)).name; };
    const auto air = [&](int bx, int by, int bz) { return registry_->isAir(renderer_.level().block(bx, by, bz)); };
    if (name(x, y - 1, z) == "snow_block" && name(x, y - 2, z) == "snow_block") {
        if (only) return true;
        for (int i = 0; i < 3; ++i) setBlock(x, y - i, z, Block::Air);
        advancementEvent("summoned_entity", "snow_golem");
        if (Mob* g = mobSim_->spawn("snow_golem", x + 0.5, y - 2 + 0.05, z + 0.5, true)) g->yaw = g->yawo = player_.yaw + 180.0f;
        return true;
    }
    // CarvedPumpkinBlock.trySpawnGolem's copper golem: a pumpkin on a block of #copper. The golem stands where the pumpkin was, at the
    // block's stage of oxidation, and the block becomes the copper chest of its kind, facing as the pumpkin did.
    if (const std::string copper = name(x, y - 1, z); copper.ends_with("copper_block") || copper.ends_with("exposed_copper") || copper.ends_with("weathered_copper") ||
                                                       copper.ends_with("oxidized_copper")) {
        if (copper.find("raw_") != std::string::npos) return false;
        if (only) return true;
        const std::string waxed = copper.starts_with("waxed_") ? "waxed_" : "";
        const std::string_view bare = std::string_view(copper).substr(waxed.size());
        const int weather = bare.starts_with("exposed") ? 1 : bare.starts_with("weathered") ? 2 : bare.starts_with("oxidized") ? 3 : 0;
        static const char* const kStages[4] = {"", "exposed_", "weathered_", "oxidized_"};
        const std::string facing(registry_->get(renderer_.level().block(x, y, z), "facing"));
        setBlock(x, y, z, Block::Air);
        if (const auto chest = registry_->find(waxed + kStages[weather] + "copper_chest")) setBlock(x, y - 1, z, registry_->with(*chest, "facing", facing));
        advancementEvent("summoned_entity", "copper_golem");
        if (Mob* g = mobSim_->spawn("copper_golem", x + 0.5, y + 0.05, z + 0.5, true)) {
            g->yaw = g->yawo = player_.yaw + 180.0f;
            g->weather = weather;
        }
        playWorldSound("entity.copper_golem.spawn", SoundSource::Blocks, 1.0f, 1.0f, nullptr);
        return true;
    }
    if (name(x, y - 1, z) != "iron_block" || name(x, y - 2, z) != "iron_block") return false;
    for (int axis = 0; axis < 2; ++axis) {
        const int ax = axis == 0 ? 1 : 0, az = axis == 0 ? 0 : 1;
        if (name(x - ax, y - 1, z - az) != "iron_block" || name(x + ax, y - 1, z + az) != "iron_block") continue;
        if (!air(x - ax, y - 2, z - az) || !air(x + ax, y - 2, z + az)) continue;
        if (only) return true;
        for (int i = -1; i <= 1; ++i) setBlock(x + i * ax, y - 1, z + i * az, Block::Air);
        setBlock(x, y, z, Block::Air);
        setBlock(x, y - 2, z, Block::Air);
        advancementEvent("summoned_entity", "iron_golem");
        if (Mob* g = mobSim_->spawn("iron_golem", x + 0.5, y - 2 + 0.05, z + 0.5, true)) g->yaw = g->yawo = axis == 0 ? 0.0f : 90.0f;
        return true;
    }
    return false;
}

// CopperGolemStatueBlock: an axe on an unoxidized, unwaxed statue wakes it into a golem again (an axe on the others scrapes them, as any
// copper: useToolOnBlock); anything else, the bare hand too, turns it to its next pose, but honeycomb, which waxes it.
bool GameSession::useGolemStatue(int x, int y, int z) {
    const Block b = renderer_.level().block(x, y, z);
    const std::string& name = registry_->type(b).name;
    if (!name.ends_with("copper_golem_statue")) return false;
    const std::string held = inventory_.selectedItem().isEmpty() ? std::string() : inventory_.selectedItem().type().name;
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    if (held.ends_with("_axe")) {
        if (name != "copper_golem_statue" || !mobSim_) return false;
        const std::string_view f = registry_->get(b, "facing");
        const float yaw = f == "west" ? 90.0f : f == "north" ? 180.0f : f == "east" ? 270.0f : 0.0f;
        const auto water = registry_->find("water");
        const BlockStorage* named = storages_.find({x, y, z});
        const std::string golem = named != nullptr ? named->data.getString("CustomName") : std::string();
        setBlock(x, y, z, registry_->get(b, "waterlogged") == "true" && water ? *water : Block::Air);
        if (Mob* g = mobSim_->spawn("copper_golem", x + 0.5, y, z + 0.5, true)) g->yaw = g->yawo = yaw, g->customName = golem;
        if (!creative()) damageHeldTool(1);
        playWorldSound("entity.copper_golem.spawn", SoundSource::Blocks, 1.0f, 1.0f, &at);
        return true;
    }
    if (held == "honeycomb" && !name.starts_with("waxed_")) return false;
    const std::string_view pose = registry_->get(b, "copper_golem_pose");
    setBlock(x, y, z, registry_->with(b, "copper_golem_pose", pose == "standing" ? "sitting" : pose == "sitting" ? "running" : pose == "running" ? "star" : "standing"));
    playWorldSound("entity.copper_golem_become_statue", SoundSource::Blocks, 1.0f, 1.0f, &at);
    return true;
}

}  // namespace falcon
