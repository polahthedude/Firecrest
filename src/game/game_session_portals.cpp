// GameSession: the Nether portal (PortalShape, NetherPortalBlock, PortalForcer in a simpler form), the way into the End, and the arrival in a new dimension.
#include "falcon/game/game_session.hpp"

#include "falcon/render/hand_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/player.hpp"

#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace falcon {
namespace {

int fl(double v) { return static_cast<int>(std::floor(v)); }

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// The shape of a portal

bool GameSession::isBlockNamed(Block b, const char* name) const {
    if (b == Block::Air) return std::string(name) == "air";
    const StateInfo& info = registry_->state(b);
    return registry_->type(static_cast<int>(info.block)).name == name;
}

// PortalShape.isEmpty: air, fire or portal.
bool GameSession::portalEmpty(Block b) const { return b == Block::Air || registry_->isAir(b) || isBlockNamed(b, "fire") || isBlockNamed(b, "nether_portal"); }

// A frame for a portal in the plane of `axis` (0: x, 1: z) round the empty cell (x, y, z): its lowest left cell, its width and height in cells of the opening; false if there is none.
bool GameSession::findPortalFrame(int x, int y, int z, int axis, PortalFrame& out) const {
    const Level& level = renderer_.level();
    const int dx = axis == 0 ? 1 : 0, dz = axis == 0 ? 0 : 1;
    const auto empty = [&](int px, int py, int pz) { return portalEmpty(level.block(px, py, pz)); };
    const auto frameBlock = [&](int px, int py, int pz) { return isBlockNamed(level.block(px, py, pz), "obsidian"); };
    if (!empty(x, y, z)) return false;
    int y0 = y;
    for (int i = 0; i < 21 && empty(x, y0 - 1, z); ++i) --y0;
    if (!frameBlock(x, y0 - 1, z)) return false;
    // The left end: cells that are empty with frame under them, then a frame block.
    int left = 0;
    while (left < 21 && empty(x - (left + 1) * dx, y0, z - (left + 1) * dz) && frameBlock(x - (left + 1) * dx, y0 - 1, z - (left + 1) * dz)) ++left;
    if (!frameBlock(x - (left + 1) * dx, y0, z - (left + 1) * dz)) return false;
    const int lx = x - left * dx, lz = z - left * dz;
    int width = 1;
    while (width < 22 && empty(lx + width * dx, y0, lz + width * dz) && frameBlock(lx + width * dx, y0 - 1, lz + width * dz)) ++width;
    if (width < 2 || width > 21 || !frameBlock(lx + width * dx, y0, lz + width * dz)) return false;
    // The height: each row is empty between two frame blocks, up to a row that is frame all the way across.
    int height = 0;
    for (; height < 22; ++height) {
        const int ry = y0 + height;
        if (!frameBlock(lx - dx, ry, lz - dz) || !frameBlock(lx + width * dx, ry, lz + width * dz)) return false;
        bool allFrame = true, allEmpty = true;
        for (int i = 0; i < width; ++i) {
            const bool f = frameBlock(lx + i * dx, ry, lz + i * dz), e = empty(lx + i * dx, ry, lz + i * dz);
            allFrame = allFrame && f;
            allEmpty = allEmpty && e;
        }
        if (allFrame) break;
        if (!allEmpty) return false;
    }
    if (height < 3 || height > 21) return false;
    out = {lx, y0, lz, axis, width, height};
    return true;
}

// FireBlock.onPlace -> PortalShape.findEmptyPortalShape(...).createPortalBlocks: fire inside an empty frame fills it with portal.
bool GameSession::tryLightPortal(int x, int y, int z) {
    if (remote_ || dimension_ == 2 || !gameRuleOn("allow_entering_nether_using_portals")) return false;
    const auto portal = registry_->find("nether_portal");
    if (!portal) return false;
    for (int axis = 0; axis < 2; ++axis) {
        PortalFrame f;
        if (!findPortalFrame(x, y, z, axis, f)) continue;
        // (a frame that already holds portal is lit)
        bool anyPortal = false;
        const int dx = axis == 0 ? 1 : 0, dz = axis == 0 ? 0 : 1;
        for (int i = 0; i < f.width && !anyPortal; ++i) {
            for (int j = 0; j < f.height && !anyPortal; ++j) anyPortal = isBlockNamed(renderer_.level().block(f.x + i * dx, f.y + j, f.z + i * dz), "nether_portal");
        }
        if (anyPortal) continue;
        const Block lit = registry_->with(*portal, "axis", axis == 0 ? "x" : "z");
        portalEdit_ = true;
        for (int i = 0; i < f.width; ++i) {
            for (int j = 0; j < f.height; ++j) setBlock(f.x + i * dx, f.y + j, f.z + i * dz, lit);
        }
        portalEdit_ = false;
        const std::array<double, 3> at = {f.x + 0.5 * f.width * dx + 0.5, f.y + 0.5, f.z + 0.5 * f.width * dz + 0.5};
        playWorldSound("block.portal.ambient", SoundSource::Blocks, 1.0f, 1.0f, &at);
        return true;
    }
    return false;
}

// NetherPortalBlock.updateShape: a portal block whose frame was broken (a neighbour in its plane that is neither frame nor portal) turns to air, and its neighbours look again.
void GameSession::checkPortalsAround(int x, int y, int z) {
    if (remote_ || portalEdit_) return;
    std::vector<std::array<int, 3>> pending{{x, y, z}};
    portalEdit_ = true;
    for (int guard = 0; !pending.empty() && guard < 1024; ++guard) {
        const std::array<int, 3> c = pending.back();
        pending.pop_back();
        static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
        for (const auto& d : kDir) {
            const int nx = c[0] + d[0], ny = c[1] + d[1], nz = c[2] + d[2];
            const Block here = renderer_.level().block(nx, ny, nz);
            if (!isBlockNamed(here, "nether_portal")) continue;
            const bool alongX = registry_->get(here, "axis") == "x";
            bool ok = true;
            const int steps[4][3] = {{0, -1, 0}, {0, 1, 0}, {alongX ? -1 : 0, 0, alongX ? 0 : -1}, {alongX ? 1 : 0, 0, alongX ? 0 : 1}};
            for (const auto& s : steps) {
                const Block other = renderer_.level().block(nx + s[0], ny + s[1], nz + s[2]);
                ok = ok && (isBlockNamed(other, "obsidian") || (isBlockNamed(other, "nether_portal") && registry_->get(other, "axis") == registry_->get(here, "axis")));
            }
            if (!ok) {
                setBlock(nx, ny, nz, Block::Air);
                pending.push_back({nx, ny, nz});
            }
        }
    }
    portalEdit_ = false;
}

// ---------------------------------------------------------------------------------------------------------------
// Standing in a portal

bool GameSession::playerInsideBlock(const char* name) const {
    const Aabb box = player_.boundingBox();
    for (int bx = fl(box.minX); bx <= fl(box.maxX); ++bx) {
        for (int by = fl(box.minY); by <= fl(box.maxY); ++by) {
            for (int bz = fl(box.minZ); bz <= fl(box.maxZ); ++bz) {
                if (isBlockNamed(renderer_.level().block(bx, by, bz), name)) return true;
            }
        }
    }
    return false;
}

// Entity.handlePortal: four seconds in a portal (at once in creative) and the player is taken through; the purple fades in meanwhile and out again once they step out.
void GameSession::tickPortal() {
    // FALCON_TEST_NETHER=<s>: to the Nether that long after the world is ready (a test aid: the trip without building a portal).
    static const char* testNether = std::getenv("FALCON_TEST_NETHER");
    static int testTicks = 0;
    if (testNether != nullptr && ready_ && dimension_ == 0 && ++testTicks == std::atoi(testNether) * 20) travelTo(1, player_.x / 8.0, 70.0, player_.z / 8.0, true);
    // FALCON_TEST_RETURN=<s>: and back to the Overworld's spawn that long after the Nether is ready.
    static const char* testReturn = std::getenv("FALCON_TEST_RETURN");
    static int returnTicks = 0;
    if (testReturn != nullptr && ready_ && dimension_ == 1 && ++returnTicks == std::atoi(testReturn) * 20) travelTo(0, worldSpawn()[0], worldSpawn()[1], worldSpawn()[2], false);
    // FALCON_TEST_COMMANDS=fill ~2 ~3 ~2 ~6 ~5 ~6 chest;summon pig;...: chat commands, the next one every half second, over and over (a test aid: meshes
    // of blocks, block entities and mobs made and let go for minutes, ports/wii/test_inputs/mesh_stress.txt).
    static const char* const testCommands = std::getenv("FALCON_TEST_COMMANDS");
    // FALCON_TEST_COMMANDS_ONCE=1: the list is run once and then left alone (its chat feedback otherwise covers the middle of the picture).
    static const bool testOnce = std::getenv("FALCON_TEST_COMMANDS_ONCE") != nullptr;
    static bool testDone = false;
    static int commandTicks = 0;
    if (testCommands != nullptr && *testCommands != 0 && ready_ && !dead_ && !testDone && ++commandTicks % 10 == 0) {
        // FALCON_TEST_HOLD_MB=n: that much of the heap taken first, in 64 KB pieces (a fuller world than the test's).
        static const std::vector<std::unique_ptr<char[]>> held = [] {
            std::vector<std::unique_ptr<char[]>> out;
            const char* const mb = std::getenv("FALCON_TEST_HOLD_MB");
            for (int i = mb != nullptr ? std::atoi(mb) * 16 : 0; i > 0; --i) out.push_back(std::make_unique<char[]>(64 * 1024));
            return out;
        }();
        static const char* next = testCommands;
        const char* const end = std::strchr(next, ';');
        const std::string line = end != nullptr ? std::string(next, end) : std::string(next);
        log::line("[command] /%s", line.c_str());
        if (!remote_) runCommand(line);
        else chatInput(line[0] == '>' ? line.substr(1) : "/" + line);  // (on a server; ">hello" says it)
        if (end != nullptr && end[1] != 0) {
            next = end + 1;
        } else {
            next = testCommands;
            testDone = testOnce;
        }
    }
    if (remote_ || !ready_ || dead_) return;
    const bool inNether = playerInsideBlock("nether_portal");
    const bool inEnd = playerInsideBlock("end_portal");
    const int delay = creative() ? std::atoi(gameRules_.count("players_nether_portal_creative_delay") ? gameRules_.at("players_nether_portal_creative_delay").c_str() : "0")
                                 : std::atoi(gameRules_.count("players_nether_portal_default_delay") ? gameRules_.at("players_nether_portal_default_delay").c_str() : "80");
    if (inNether || inEnd) {
        mountComes_ = true;
        if (portalLocked_) {  // (just arrived through a portal: it does not work again until the player has stepped out)
            portalTicks_ = 0;
        } else {
            if (portalTicks_ == 0) playWorldSound("block.portal.trigger", SoundSource::Players, 0.25f, randomFloat() * 0.4f + 0.8f);
            ++portalTicks_;
            if (inEnd || portalTicks_ >= std::max(1, delay) || mount_ != 0) {  // (a mount waits for nothing, and takes its rider along)
                if (inEnd) {
                    if (dimension_ == 2) {  // the way home: the fight is won, the exit portal
                        if (!dragonDead_) return void(mountComes_ = false);
                        returnFromEnd();
                    } else {
                        travelTo(2, 100.5, 49.0, 0.5, true);
                    }
                } else {
                    const int target = dimension_ == 1 ? 0 : 1;
                    const double scale = target == 1 ? 1.0 / 8.0 : 8.0;
                    const double nx = std::clamp(player_.x * scale, -2.9999984e7, 2.9999984e7), nz = std::clamp(player_.z * scale, -2.9999984e7, 2.9999984e7);
                    if (target == 1) netherFrom_ = std::array<double, 3>{player_.x, player_.y, player_.z};
                    else if (netherFrom_) {  // (NetherTravelTrigger: from where they went in to where they come out)
                        AdvancementContext c;
                        c.number("distance.horizontal", std::hypot(nx - (*netherFrom_)[0], nz - (*netherFrom_)[2]));
                        advancementEvent("nether_travel", std::move(c));
                        netherFrom_.reset();
                    }
                    travelTo(target, nx, std::clamp(player_.y, target == 1 ? 33.0 : static_cast<double>(kMinY) + 5.0, target == 1 ? 118.0 : 300.0), nz, true);
                    playWorldSound("block.portal.travel", SoundSource::Players, 0.25f, randomFloat() * 0.4f + 0.8f);
                }
            }
        }
        mountComes_ = false;
    } else {
        portalLocked_ = false;
        portalTicks_ = std::max(0, portalTicks_ - 4);
    }
    portalOverlayO_ = portalOverlay_;
    const float target = inNether && !portalLocked_ ? std::min(1.0f, static_cast<float>(portalTicks_) / 80.0f) : 0.0f;
    portalOverlay_ = target > portalOverlay_ ? target : std::max(target, portalOverlay_ - 0.05f);
}

// ---------------------------------------------------------------------------------------------------------------
// The End's gateways

// The highest full block within `reach` of (x, z) (TheEndGatewayBlockEntity.findTallestBlock); y 0 when there is none.
std::array<int, 3> GameSession::tallestBlock(int x, int z, int reach, bool bedrockToo) const {
    const Level& level = renderer_.level();
    std::array<int, 3> best{x, 0, z};
    for (int bx = x - reach; bx <= x + reach; ++bx) {
        for (int bz = z - reach; bz <= z + reach; ++bz) {
            if ((bx == x && bz == z && !bedrockToo) || !level.isLoaded(bx, bz)) continue;
            for (int y = 255; y > best[1]; --y) {
                const Block b = level.block(bx, y, bz);
                if (!registry_->state(b).has(kStateFullCollision) || (!bedrockToo && isBlockNamed(b, "bedrock"))) continue;
                best = {bx, y, bz};
                break;
            }
        }
    }
    return best;
}

// EndGatewayBlock.entityInside with TheEndGatewayBlockEntity.getPortalPosition: an end_gateway takes the player across at once. One with
// a known exit (worldgen's, or one that was used before) leads there; a new one of the dragon's looks for the outer islands along its
// own direction. Either way the player waits over the place until its chunks are in, then finishGatewayTrip finds the ground.
void GameSession::tickEndGateway() {
    std::erase_if(gatewayBeams_, [&](const GatewayBeam& b) { return gameTime_ - b.start >= (b.spawning ? 200 : 40); });
    if (gameTime_ % 2400 == 0) {  // (TheEndGatewayBlockEntity.portalTick: the beam now and then with nobody using it)
        for (const auto& p : endPortals_)
            if (p.gateway) gatewayBeams_.push_back({p.pos, gameTime_, false});
    }
    if (gatewayTrip_.pending) {
        finishGatewayTrip();
        return;
    }
    if (islandSearch_) {  // (the player waits by the gateway until it is known where it leads)
        if (islandSearch_->done.load(std::memory_order_acquire)) startGatewayTrip(std::exchange(islandSearch_, nullptr)->trip);
        else if (islandSearch_.use_count() == 1 && !islandSearch_->done.load(std::memory_order_acquire)) searchForIsland();  // (the job was dropped with the others waiting)
        return;
    }
    if (gatewayCooldown_ > 0) --gatewayCooldown_;
    if (gatewayCooldown_ > 0) return;
    GatewayTrip trip;
    // The player's own ender pearl going in takes them across too (between its caps of bedrock a gateway is only one block high).
    Projectile* pearl = nullptr;
    if (mobSim_) {
        for (Projectile& p : mobSim_->projectiles()) {
            if (p.kind != Projectile::Kind::EnderPearl || p.ownerId != -1 || p.age >= 100000) continue;
            for (double t = 0.0; t <= 1.0 && pearl == nullptr; t += 0.25) {
                const std::array<int, 3> c = {fl(p.xo + (p.x - p.xo) * t), fl(p.yo + (p.y - p.yo) * t), fl(p.zo + (p.z - p.zo) * t)};
                if (isBlockNamed(renderer_.level().block(c[0], c[1], c[2]), "end_gateway")) pearl = &p, trip.from = c;
            }
            if (pearl != nullptr) break;
        }
    }
    if (pearl == nullptr && !playerInsideBlock("end_gateway")) return;
    if (pearl != nullptr) pearl->age = 100000;
    advancementEvent("enter_block", "end_gateway");
    const Aabb box = player_.boundingBox();
    for (int bx = fl(box.minX); bx <= fl(box.maxX); ++bx)
        for (int by = fl(box.minY); by <= fl(box.maxY); ++by)
            for (int bz = fl(box.minZ); bz <= fl(box.maxZ); ++bz)
                if (pearl == nullptr && isBlockNamed(renderer_.level().block(bx, by, bz), "end_gateway")) trip.from = {bx, by, bz};
    bool exact = false;
    {
        const std::lock_guard<std::mutex> lock(gatewayExits_->mutex);
        const auto it = gatewayExits_->byPos.find(trip.from);
        if (it != gatewayExits_->byPos.end()) {
            trip.exit = it->second.exit;
            exact = it->second.exact;
            trip.known = true;
        }
    }
    gatewayCooldown_ = 40;
    gatewayBeams_.push_back({trip.from, gameTime_, false});
    if (exact) {
        sendMount(2);
        player_.setPosition(trip.exit[0] + 0.5, trip.exit[1], trip.exit[2] + 0.5);
        player_.vx = player_.vy = player_.vz = 0.0;
        holdForLoading();
        return;
    }
    if (!trip.known) {
        const double gx = trip.from[0], gz = trip.from[2], len = std::sqrt(gx * gx + gz * gz);
        if (len < 1.0 || dims_[2].pipeline == nullptr) return;
        islandSearch_ = std::make_shared<IslandSearch>();
        islandSearch_->trip = trip;
        searchForIsland();
        return;
    }
    startGatewayTrip(trip);
}

// findExitPortalXZPosTentative: from 1024 blocks out along the gateway's own direction, back toward the middle while there is land, then out again
// until there is. On a worker: up to 32 chunks are made for it, 0.39 s on a PC and seconds on the Wii.
void GameSession::searchForIsland() {
    renderer_.runOnWorker([search = islandSearch_, pipeline = dims_[2].pipeline] {
        const double gx = search->trip.from[0], gz = search->trip.from[2], len = std::sqrt(gx * gx + gz * gz);
        double x = gx / len * 1024.0, z = gz / len * 1024.0;
        // The small islands are features, not terrain: a chunk with no ground is made whole to look for one (thrown away after, and nearly all
        // empty). FALCON_GATEWAY_ISLANDS=0 goes by the ground alone.
        static const char* const islands = std::getenv("FALCON_GATEWAY_ISLANDS");
        static const bool features = islands == nullptr || std::string_view(islands) != "0";
        const auto land = [&] {
            std::array<std::int16_t, 256> heights{};
            pipeline->lodHeights(chunkOf(fl(x)), chunkOf(fl(z)), heights, nullptr, nullptr);
            if (std::any_of(heights.begin(), heights.end(), [](std::int16_t y) { return y > 0; })) return true;  // (the void reads as its floor, y 0)
            if (!features) return false;
            worldgen::ChunkExtras extras;
            const auto chunk = pipeline->generate(chunkOf(fl(x)), chunkOf(fl(z)), extras);
            return chunk != nullptr && std::any_of(chunk->sections.begin(), chunk->sections.end(), [](const SectionPtr& s) { return s != nullptr; });
        };
        try {
            for (int i = 0; i < 16 && land(); ++i) x -= gx / len * 16.0, z -= gz / len * 16.0;
            for (int i = 0; i < 16 && !land(); ++i) x += gx / len * 16.0, z += gz / len * 16.0;
        } catch (const std::bad_alloc&) {  // (the Wii: there is no room to look on; with no land there an island is made)
        }
        search->trip.exit = {fl(x), 75, fl(z)};
        search->done.store(true, std::memory_order_release);
    });
}

void GameSession::startGatewayTrip(GatewayTrip trip) {
    trip.pending = true;
    gatewayTrip_ = trip;
    sendMount(2);
    falcon::log::line("the end_gateway at %d %d %d leads to %d %d %d%s\n", trip.from[0], trip.from[1], trip.from[2], trip.exit[0], trip.exit[1], trip.exit[2],
                      trip.known ? "" : " (a new way)");
    player_.setPosition(trip.exit[0] + 0.5, trip.exit[1] + 3.0, trip.exit[2] + 0.5);
    player_.vx = player_.vy = player_.vz = 0.0;
    holdForLoading();  // (the loading screen, as for /tp)
}

void GameSession::finishGatewayTrip() {
    GatewayTrip& trip = gatewayTrip_;
    const Level& level = renderer_.level();
    player_.setPosition(trip.exit[0] + 0.5, trip.exit[1] + 3.0, trip.exit[2] + 0.5);  // (held there till the ground is in)
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    const int cx = chunkOf(trip.exit[0]), cz = chunkOf(trip.exit[2]);
    for (int dz = -1; dz <= 1; ++dz)
        for (int dx = -1; dx <= 1; ++dx)
            if (!level.isLoaded((cx + dx) * 16, (cz + dz) * 16)) return;
    trip.pending = false;
    if (!trip.known) {
        // findValidSpawnInChunk: the end stone of the chunk with two free blocks over it that is nearest the middle of the End.
        const std::optional<Block> endStone = registry_->find("end_stone");
        std::array<int, 3> ground{};
        double nearest = 1.0e18;
        for (int x = cx * 16; x < cx * 16 + 16; ++x) {
            for (int z = cz * 16; z < cz * 16 + 16; ++z) {
                for (int y = 30; y < 128 && endStone; ++y) {
                    const double d = static_cast<double>(x) * x + static_cast<double>(y) * y + static_cast<double>(z) * z;
                    if (d >= nearest || level.block(x, y, z) != *endStone || registry_->state(level.block(x, y + 1, z)).has(kStateFullCollision) ||
                        registry_->state(level.block(x, y + 2, z)).has(kStateFullCollision)) continue;
                    nearest = d;
                    ground = {x, y, z};
                }
            }
        }
        if (nearest > 1.0e17 && endStone) {  // none: an island of its own (EndIslandFeature: discs, smaller each layer down)
            ground = {trip.exit[0], 75, trip.exit[2]};
            float radius = static_cast<float>(static_cast<int>(randomFloat() * 3.0f)) + 4.0f;
            for (int dy = 0; radius > 0.5f; --dy) {
                const int r = static_cast<int>(std::ceil(radius));
                for (int dx = -r; dx <= r; ++dx)
                    for (int dz = -r; dz <= r; ++dz)
                        if (static_cast<float>(dx * dx + dz * dz) <= (radius + 1.0f) * (radius + 1.0f)) setBlock(ground[0] + dx, 75 + dy, ground[2] + dz, *endStone);
                radius -= static_cast<float>(static_cast<int>(randomFloat() * 2.0f)) + 0.5f;
            }
        }
        // The gateway home, 10 over the highest block within 16. (Kept inside the chunks that are in: a block put outside them is lost.)
        std::array<int, 3> top = tallestBlock(ground[0], ground[2], 16, true);
        top[0] = std::clamp(top[0], cx * 16 - 15, cx * 16 + 30);
        top[2] = std::clamp(top[2], cz * 16 - 15, cz * 16 + 30);
        trip.exit = {top[0], top[1] + 10, top[2]};
        placeGatewayAt(trip.exit[0], trip.exit[1], trip.exit[2]);
        const std::lock_guard<std::mutex> lock(gatewayExits_->mutex);
        gatewayExits_->byPos[trip.from] = {trip.exit, false, true};
        gatewayExits_->byPos[trip.exit] = {trip.from, false, true};
    }
    // findExitPosition: on the highest block within 5 of the exit (not bedrock, not under the gateway itself).
    const std::array<int, 3> stand = tallestBlock(trip.exit[0], trip.exit[2], 5, false);
    if (stand[1] > 0) player_.setPosition(stand[0] + 0.5, stand[1] + 1.0, stand[2] + 0.5);
    gatewayCooldown_ = 40;
    gatewayBeams_.push_back({trip.exit, gameTime_, false});
    falcon::log::line("the end_gateway took the player to %d %d %d\n", fl(player_.x), fl(player_.y), fl(player_.z));
}

// ---------------------------------------------------------------------------------------------------------------
// Arriving

// The first free place at (or near, within five blocks) where the player was put: out of the rock they might stand in.
void GameSession::liftOutOfBlocks() {
    for (int i = 0; i < 120 && aabbCollides(renderer_.level(), player_.boundingBox()); ++i) player_.setPosition(player_.x, player_.y + 1.0, player_.z);
}

// PlayerSpawnFinder: a player new to the world, or back from death with no bed, stands on a random free column within respawn_radius of the
// world spawn: the columns tried in the game's order (a step coprime to their count from a random start), each the game's respawn column
// (PlayerSpawnFinder.getOverworldRespawnPos) and free of blocks and liquid for the player. Only loaded columns are tried; the spawn itself
// when none will do. The Overworld only, and not in adventure mode (the world border is not counted).
void GameSession::spreadFromSpawn() {
    player_.setPosition(worldSpawn()[0], worldSpawn()[1], worldSpawn()[2]);
    if (!overworld_ || dimension_ != 0 || info_.gameType == 2) return liftOutOfBlocks();
    const Level& level = renderer_.level();
    const worldgen::BlockFacts& facts = overworld_->blockFacts();
    const auto liquidIn = [&](const Aabb& box) {
        for (int bx = fl(box.minX); bx <= fl(box.maxX); ++bx)
            for (int by = fl(box.minY); by <= fl(box.maxY); ++by)
                for (int bz = fl(box.minZ); bz <= fl(box.maxZ); ++bz)
                    if (registry_->state(level.block(bx, by, bz)).has(kStateLiquid)) return true;
        return false;
    };
    const int radius = std::max(0, std::atoi(gameRuleValue("respawn_radius").c_str()));
    const long long side = 2LL * radius + 1;
    const long long count = std::min<long long>(side * side, 2147483647LL);
    const long long step = count <= 16 ? count - 1 : 17;
    const long long start = std::uniform_int_distribution<long long>(0, count - 1)(rng_);
    const int sx = fl(worldSpawn()[0]), sz = fl(worldSpawn()[2]);
    for (long long n = 0; n < count; ++n) {
        const long long i = (start + step * n) % count;
        const int x = sx + static_cast<int>(i % side) - radius, z = sz + static_cast<int>(i / side) - radius;
        if (!level.isLoaded(x, z)) continue;
        // The column's MOTION_BLOCKING top, then down from just above it to the first block with a full top face (none under liquid, and
        // none where the top is a liquid over the ocean floor).
        int top = kMinY - 1, surface = kMinY - 1, floor = kMinY - 1;
        for (int y = kMinY + kSectionCount * 16 - 1; y >= kMinY && floor < kMinY; --y) {
            const std::uint8_t f = facts.flags(level.block(x, y, z));
            if (surface < kMinY && !(f & worldgen::BlockFacts::kAir)) surface = y;
            if (top < kMinY && (f & worldgen::BlockFacts::kMotionBlocking)) top = y;
            if (f & worldgen::BlockFacts::kSolidMotion) floor = y;
        }
        if (top < kMinY || (surface <= top && surface > floor)) continue;
        for (int y = top + 1; y >= kMinY; --y) {
            const Block b = level.block(x, y, z);
            if (facts.isFluid(b)) break;
            if (!registry_->state(b).has(kStateFullCollision)) continue;
            player_.setPosition(x + 0.5, y + 1.0, z + 0.5);
            if (!aabbCollides(level, player_.boundingBox()) && !liquidIn(player_.boundingBox())) {
                falcon::log::line("spawned at %d %d %d (%lld columns tried within %d of the spawn)\n", x, y + 1, z, n + 1, radius);
                return;
            }
            break;
        }
    }
    player_.setPosition(worldSpawn()[0], worldSpawn()[1], worldSpawn()[2]);
    liftOutOfBlocks();
}

// PortalForcer.findClosestPortal: the portal block nearest to the point, within the radius (the Nether's destination: 16 blocks, the Overworld's 128).
bool GameSession::findClosestPortal(double x, double z, int radius, PortalFrame& out) const {
    const Level& level = renderer_.level();
    const int cx0 = chunkOf(fl(x) - radius), cx1 = chunkOf(fl(x) + radius), cz0 = chunkOf(fl(z) - radius), cz1 = chunkOf(fl(z) + radius);
    const auto portal = registry_->findBlock("nether_portal");
    if (!portal) return false;
    double best = 1.0e18;
    std::array<int, 3> found{0, 0, 0};
    bool any = false;
    for (int cz = cz0; cz <= cz1; ++cz) {
        for (int cx = cx0; cx <= cx1; ++cx) {
            const Chunk* chunk = level.chunk({cx, cz});
            if (chunk == nullptr) continue;
            for (int sy = 0; sy < kSectionCount; ++sy) {
                const SectionPtr& section = chunk->sections[static_cast<std::size_t>(sy)];
                if (!section || section->isUniform()) continue;
                bool maybe = section->packing == Packing::Wide;
                for (const Block b : section->palette) maybe = maybe || registry_->state(b).block == *portal;
                if (!maybe) continue;
                for (int ly = 0; ly < 16; ++ly) {
                    for (int lz = 0; lz < 16; ++lz) {
                        for (int lx = 0; lx < 16; ++lx) {
                            if (registry_->state(section->at(lx, ly, lz)).block != *portal) continue;
                            const double dx = cx * 16 + lx + 0.5 - x, dz = cz * 16 + lz + 0.5 - z;
                            const double d = dx * dx + dz * dz;
                            const int y = kMinY + sy * 16 + ly;
                            if (d < best || (d == best && y < found[1])) {
                                best = d;
                                found = {cx * 16 + lx, y, cz * 16 + lz};
                                any = true;
                            }
                        }
                    }
                }
            }
        }
    }
    if (!any || best > static_cast<double>(radius) * radius) return false;
    // The frame it belongs to: from the lowest portal block of its column, along its axis.
    const Block b = level.block(found[0], found[1], found[2]);
    const int axis = registry_->get(b, "axis") == "x" ? 0 : 1;
    int y = found[1];
    while (isBlockNamed(level.block(found[0], y - 1, found[2]), "nether_portal")) --y;
    return findPortalFrame(found[0], y, found[2], axis, out);
}

// EnderEyeItem: twelve end portal frames in a ring round a 3 by 3 square, every one with its eye in, and the square fills with the portal into the End.
void GameSession::tryActivateEndPortal(int x, int y, int z) {
    const auto portal = registry_->find("end_portal");
    if (!portal) return;
    const Level& level = renderer_.level();
    const auto filledFrame = [&](int px, int pz) {
        const Block b = level.block(px, y, pz);
        return isBlockNamed(b, "end_portal_frame") && registry_->get(b, "eye") == "true";
    };
    for (int cx = x - 3; cx <= x + 3; ++cx) {
        for (int cz = z - 3; cz <= z + 3; ++cz) {
            bool ring = true;
            for (int i = -1; i <= 1 && ring; ++i) {
                ring = filledFrame(cx + 2, cz + i) && filledFrame(cx - 2, cz + i) && filledFrame(cx + i, cz + 2) && filledFrame(cx + i, cz - 2);
            }
            if (!ring) continue;
            portalEdit_ = true;
            for (int dx = -1; dx <= 1; ++dx) {
                for (int dz = -1; dz <= 1; ++dz) setBlock(cx + dx, y, cz + dz, *portal);
            }
            portalEdit_ = false;
            const std::array<double, 3> at = {cx + 0.5, y + 0.5, cz + 0.5};
            globalSound("block.end_portal.spawn", SoundSource::Blocks, 1.0f, at);
            return;
        }
    }
}

// PortalForcer.createPortal: a frame of obsidian four wide and five high with a platform of obsidian under and in front of it, at the best open place near the point.
void GameSession::createPortalAt(double x, double yHint, double z, int dimension, PortalFrame& out) {
    const Level& level = renderer_.level();
    const int bx = fl(x), bz = fl(z);
    const int top = dimension == 1 ? 118 : std::min(kMaxY - 6, 300), bottom = dimension == 1 ? 33 : kMinY + 6;
    int bestX = bx, bestY = std::clamp(fl(yHint), bottom, top), bestZ = bz;
    double best = 1.0e18;
    bool found = false;
    const auto openAt = [&](int px, int py, int pz) {  // room for the frame (4 wide along x, 5 high) with ground under it
        for (int a = -1; a <= 2; ++a) {
            for (int h = 0; h <= 3; ++h) {
                const Block b = level.block(px + a, py + h, pz);
                if (mobBlocks(b) || mobHazard(b)) return false;
            }
        }
        for (int a = -1; a <= 2; ++a) {
            if (!mobBlocks(level.block(px + a, py - 1, pz))) return false;
        }
        return true;
    };
    for (int dz = -16; dz <= 16; ++dz) {
        for (int dx = -16; dx <= 16; ++dx) {
            const int px = bx + dx, pz = bz + dz;
            if (!level.isLoaded(px, pz)) continue;
            for (int py = top; py >= bottom; --py) {
                if (!openAt(px, py, pz)) continue;
                const double score = static_cast<double>(dx * dx + dz * dz) * 4.0 + std::abs(py - yHint);
                if (score < best) {
                    best = score;
                    bestX = px;
                    bestY = py;
                    bestZ = pz;
                    found = true;
                }
                break;  // (the highest place in a column that has room: the lower ones are caves)
            }
        }
    }
    if (!found) bestY = std::clamp(fl(yHint), bottom + 1, top - 1);
    const auto obsidian = registry_->find("obsidian");
    const auto portal = registry_->find("nether_portal");
    if (!obsidian || !portal) return;
    portalEdit_ = true;
    const Block lit = registry_->with(*portal, "axis", "x");
    for (int a = -1; a <= 2; ++a) {
        for (int h = -1; h <= 3; ++h) {
            const bool frame = a == -1 || a == 2 || h == -1 || h == 3;
            setBlock(bestX + a, bestY + h, bestZ, frame ? *obsidian : lit);
        }
    }
    // The platform: obsidian in front of the portal and behind it, and the room above it cleared (so the player does not arrive in a wall).
    for (int a = -1; a <= 2; ++a) {
        for (const int side : {-1, 1}) {
            setBlock(bestX + a, bestY - 1, bestZ + side, *obsidian);
            for (int h = 0; h <= 3; ++h) setBlock(bestX + a, bestY + h, bestZ + side, Block::Air);
        }
    }
    portalEdit_ = false;
    out = {bestX, bestY, bestZ, 0, 2, 3};
    out.x = bestX;
}

void GameSession::arriveByPortal(double x, double y, double z) {
    PortalFrame frame;
    const int radius = dimension_ == 1 ? 16 : 128;
    if (!findClosestPortal(x, z, radius, frame)) createPortalAt(x, y, z, dimension_, frame);
    const int dx = frame.axis == 0 ? 1 : 0, dz = frame.axis == 0 ? 0 : 1;
    // In the middle of the opening, at its bottom (PortalShape.getRelativePosition), facing out of it.
    player_.setPosition(frame.x + 0.5 + (frame.width - 1) * 0.5 * dx, static_cast<double>(frame.y), frame.z + 0.5 + (frame.width - 1) * 0.5 * dz);
    if (frame.axis == 0) player_.yaw = player_.yawO = 0.0f;  // (along z)
    else player_.yaw = player_.yawO = 90.0f;
    player_.vx = player_.vy = player_.vz = 0.0;
    liftOutOfBlocks();
    portalLocked_ = true;
}

// ServerLevel.makeObsidianPlatform: an obsidian floor of five by five with room above it, at the End's spawn point, and the player on it facing west.
void GameSession::placeEndPlatform() {
    const auto obsidian = registry_->find("obsidian");
    if (!obsidian) return;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dy = -1; dy <= 2; ++dy) setBlock(100 + dx, 48 + dy, dz, dy < 0 ? *obsidian : Block::Air);
        }
    }
    player_.setPosition(100.5, 49.0, 0.5);
    player_.yaw = player_.yawO = 90.0f;
    player_.pitch = player_.pitchO = 0.0f;
    player_.vx = player_.vy = player_.vz = 0.0;
    portalLocked_ = true;
}

void GameSession::creditsSeen() {
    if (remote_) remote_->sendRespawn();
}

// ---------------------------------------------------------------------------------------------------------------
// What else goes through portals

// The player's mount goes along (Entity.teleport takes the whole vehicle): out of this world now, under the player again on the other side.
void GameSession::sendMount(int dimension) {
    if (mount_ == 0 || !mobSim_) return;
    Traveller t;
    t.dimension = dimension;
    t.mobs = mobSim_->takeOut(mount_);
    t.mount = true;
    mount_ = 0;
    if (!t.mobs.items.empty()) travellers_.push_back(std::move(t));
}

// Where a traveller to this dimension comes out, once that place is loaded. A portal there is only ever one that was lit, so the world's edits
// know the nearest without the chunks being in (PoiManager's part in PortalForcer.findClosestPortalPosition); without one a new one is made.
std::optional<std::array<double, 3>> GameSession::travellerPlace(const Traveller& t) {
    const Level& level = renderer_.level();
    const auto loadedRound = [&](int x, int z) {
        for (int dz = -16; dz <= 16; dz += 16)
            for (int dx = -16; dx <= 16; dx += 16)
                if (!level.isLoaded(x + dx, z + dz)) return false;
        return true;
    };
    const auto standOn = [&](int x, int z) -> std::optional<std::array<double, 3>> {
        if (!loadedRound(x, z)) return std::nullopt;
        const std::array<int, 3> top = tallestBlock(x, z, 1, true);
        return std::array<double, 3>{x + 0.5, top[1] + 1.0, z + 0.5};
    };
    if (t.way == Traveller::Platform) return loadedRound(100, 0) ? std::optional<std::array<double, 3>>({100.5, 49.0, 0.5}) : std::nullopt;  // (the player came in over it: it is there)
    if (t.way == Traveller::Spawn) return standOn(fl(worldSpawn()[0]), fl(worldSpawn()[2]));
    if (t.way == Traveller::Gateway) {  // (one nobody has been through leads nowhere yet: it waits until the player finds out where)
        const std::lock_guard<std::mutex> lock(gatewayExits_->mutex);
        const auto it = gatewayExits_->byPos.find({fl(t.x), fl(t.y), fl(t.z)});
        if (it == gatewayExits_->byPos.end()) return std::nullopt;
        const std::array<int, 3> exit = it->second.exit;
        if (!loadedRound(exit[0], exit[2])) return std::nullopt;
        if (it->second.exact) return std::array<double, 3>{exit[0] + 0.5, static_cast<double>(exit[1]), exit[2] + 0.5};
        const std::array<int, 3> stand = tallestBlock(exit[0], exit[2], 5, false);
        if (stand[1] <= 0) return std::array<double, 3>{exit[0] + 0.5, exit[1] + 1.0, exit[2] + 0.5};
        return std::array<double, 3>{stand[0] + 0.5, stand[1] + 1.0, stand[2] + 0.5};
    }
    const int portal = registry_->findBlock("nether_portal").value_or(-1);
    std::optional<std::array<int, 3>> nearest;
    double best = 1.0e18;
    edits_->forEachNear(fl(t.x), fl(t.z), dimension_ == 1 ? 16 : 128, [&](int x, int y, int z, Block b) {
        if (registry_->state(b).block != portal) return;
        const double dx = x + 0.5 - t.x, dz = z + 0.5 - t.z, d = dx * dx + dz * dz + (y - t.y) * (y - t.y) * 1.0e-6;
        if (d < best) best = d, nearest = std::array<int, 3>{x, y, z};
    });
    PortalFrame frame;
    if (nearest) {
        const auto [x, y0, z] = *nearest;
        if (!loadedRound(x, z)) return std::nullopt;
        int y = y0;
        while (isBlockNamed(level.block(x, y - 1, z), "nether_portal")) --y;
        const Block b = level.block(x, y, z);
        if (!findPortalFrame(x, y, z, registry_->get(b, "axis") == "x" ? 0 : 1, frame)) return std::array<double, 3>{x + 0.5, static_cast<double>(y), z + 0.5};
    } else {
        if (!loadedRound(fl(t.x), fl(t.z))) return std::nullopt;
        createPortalAt(t.x, t.y, t.z, dimension_, frame);
    }
    const double half = (frame.width - 1) * 0.5;
    return std::array<double, 3>{frame.x + 0.5 + (frame.axis == 0 ? half : 0.0), static_cast<double>(frame.y), frame.z + 0.5 + (frame.axis == 0 ? 0.0 : half)};
}

// Entity.handlePortal for everything but the player: at once (no wait), then not again for 300 ticks, counted from when it is last in one.
void GameSession::tickTravellers() {
    const Level& level = renderer_.level();
    const int nether = registry_->findBlock("nether_portal").value_or(-1), end = registry_->findBlock("end_portal").value_or(-1), gateway = registry_->findBlock("end_gateway").value_or(-1);
    // ponytail: 128 may wait on the other sides at once; the rest stay on this one until there is room.
    const auto way = [&](double x, double y, double z, int& wait) -> std::optional<Traveller> {
        if (wait > 0) --wait;
        const Block b = level.block(fl(x), fl(y + 0.1), fl(z));
        if (b == Block::Air) return std::nullopt;
        const int kind = registry_->state(b).block;
        if (kind != nether && kind != end && kind != gateway) return std::nullopt;
        if (wait > 0) return wait = 300, std::nullopt;
        if (travellers_.size() >= 128) return std::nullopt;
        Traveller t;
        if (kind == nether) {
            if (dimension_ == 2 || (dimension_ == 0 && !gameRuleOn("allow_entering_nether_using_portals"))) return std::nullopt;
            t.dimension = 1 - dimension_;
            const double scale = t.dimension == 1 ? 1.0 / 8.0 : 8.0;
            t.x = std::clamp(x * scale, -2.9999984e7, 2.9999984e7), t.y = y, t.z = std::clamp(z * scale, -2.9999984e7, 2.9999984e7);
        } else if (kind == end) {
            if (dimension_ == 2 && !dragonDead_) return std::nullopt;
            t.way = dimension_ == 2 ? Traveller::Spawn : Traveller::Platform;
            t.dimension = dimension_ == 2 ? 0 : 2;
        } else {
            t.way = Traveller::Gateway;
            t.dimension = dimension_;
            t.x = std::floor(x), t.y = std::floor(y + 0.1), t.z = std::floor(z);
            gatewayBeams_.push_back({{fl(x), fl(y + 0.1), fl(z)}, gameTime_, false});
        }
        return t;
    };
    for (ItemEntity& e : itemEntities_.items()) {
        if (e.stack.isEmpty()) continue;
        std::optional<Traveller> t = way(e.x, e.y, e.z, e.portalWait);
        if (!t) continue;
        for (Traveller& o : travellers_) {  // (joins the same item waiting at the same place, as it would lying there)
            if (o.stack.isEmpty() || o.dimension != t->dimension || o.way != t->way || std::abs(o.x - t->x) > 1.0 || std::abs(o.z - t->z) > 1.0 || !isSameItemSameComponents(o.stack, e.stack)) continue;
            const int moved = std::min(e.stack.count, o.stack.maxStackSize() - o.stack.count);
            if (moved <= 0) continue;
            o.stack.grow(moved);
            e.stack.shrink(moved);
            if (e.stack.count <= 0) break;
        }
        if (e.stack.count > 0) {
            t->stack = e.stack;
            t->age = e.age;
            travellers_.push_back(std::move(*t));
        }
        e.stack = ItemStack();
    }
    std::erase_if(itemEntities_.items(), [](const ItemEntity& e) { return e.stack.isEmpty(); });
    if (mobSim_) {
        std::vector<std::pair<int, Traveller>> leaving;
        for (Mob& m : mobSim_->mobs()) {
            // (Entity.canUsePortal: not a passenger; the dragon and the Wither never)
            if (m.dead() || m.vehicle != 0 || m.id == mount_ || m.shoulder != 0 || (m.species->traits & (kMobDragon | kMobFangs)) != 0 || std::string_view(m.species->id) == "wither") continue;
            if (auto t = way(m.x, m.y, m.z, m.portalWait)) leaving.emplace_back(m.id, std::move(*t));
        }
        for (auto& [id, t] : leaving) {
            t.mobs = mobSim_->takeOut(id);
            if (!t.mobs.items.empty()) travellers_.push_back(std::move(t));
        }
    }
    if (travellers_.empty() || arrival_.pending || gatewayTrip_.pending) return;
    std::vector<Traveller> here;
    std::erase_if(travellers_, [&](Traveller& t) {
        if (t.dimension != dimension_ || (!t.mount && gameTime_ % 20 != 0)) return false;
        const auto at = t.mount ? std::optional<std::array<double, 3>>({player_.x, player_.y, player_.z}) : travellerPlace(t);
        if (!at) return false;
        t.x = (*at)[0], t.y = (*at)[1], t.z = (*at)[2];
        here.push_back(std::move(t));
        return true;
    });
    for (const Traveller& t : here) {
        if (!t.stack.isEmpty()) {
            ItemEntity& e = itemEntities_.spawn(t.stack, t.x, t.y, t.z, 0.0, 0.0, 0.0, 10, randomFloat() * 6.2831855f);
            e.age = t.age;
            e.portalWait = 300;
        } else if (mobSim_) {
            const int id = mobSim_->bring(t.mobs, t.x, t.y, t.z);
            if (t.mount && !dead_) mount_ = id;
        }
    }
    if (!here.empty()) falcon::log::line("%zu came through a portal\n", here.size());
}

NbtTag GameSession::travellersToNbt() const {
    const auto num = [](long long v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); };
    std::vector<NbtTag> list;
    for (const Traveller& t : travellers_) {
        NbtTag n = NbtTag::compound();
        n.put("way", num(t.way)).put("dimension", num(t.dimension)).put("x", num(fl(t.x))).put("y", num(fl(t.y))).put("z", num(fl(t.z))).put("age", num(t.age)).put("mount", NbtTag::ofBool(t.mount));
        if (!t.stack.isEmpty()) n.put("stack", stackToNbt(t.stack));
        else n.put("mobs", t.mobs);
        list.push_back(std::move(n));
    }
    return NbtTag::ofList(std::move(list));
}

void GameSession::travellersFromNbt(const NbtTag* list) {
    travellers_.clear();
    if (list == nullptr) return;
    for (const NbtTag& n : list->items) {
        Traveller t;
        t.way = static_cast<Traveller::Way>(std::clamp(static_cast<int>(n.getInt("way")), 0, 3));
        t.dimension = static_cast<int>(n.getInt("dimension"));
        t.x = static_cast<double>(n.getInt("x")), t.y = static_cast<double>(n.getInt("y")), t.z = static_cast<double>(n.getInt("z"));
        t.age = static_cast<int>(n.getInt("age"));
        t.mount = n.getBool("mount");
        if (const NbtTag* stack = n.get("stack")) t.stack = stackFromNbt(*stack);
        if (const NbtTag* mobs = n.get("mobs")) t.mobs = *mobs;
        if (!t.stack.isEmpty() || !t.mobs.items.empty()) travellers_.push_back(std::move(t));
    }
}

// Out of the End by its exit portal: the Overworld, at the spawn (or where the player's bed is).
void GameSession::returnFromEnd() {
    if (!seenCredits_) seenCredits_ = creditsRequested_ = true;  // (the poem plays over the way home)
    travelTo(0, worldSpawn()[0], worldSpawn()[1], worldSpawn()[2], false);
}

// The purple that fills the screen in a nether portal (Gui.renderPortalOverlay): the portal's own picture, stretched over the screen, stronger the longer the player stands there.
void GameSession::drawPortalOverlay(GuiGraphics& g, int guiWidth, int guiHeight) {
    const float strength = portalOverlay(static_cast<float>(partialTick_));
    if (strength <= 0.001f || guiHeight <= 0) return;
    const Texture2D& tex = g.textures().get("block/nether_portal.png");
    if (tex.width() <= 0) return;
    float alpha = std::min(1.0f, strength);
    if (alpha < 1.0f) alpha = alpha * alpha * 0.8f + 0.2f;
    const std::uint32_t color = (static_cast<std::uint32_t>(alpha * 255.0f) << 24) | 0x00FFFFFFu;
    g.blit(tex, 0, 0, 0.0f, 0.0f, guiWidth, guiHeight, tex.width(), tex.width(), tex.width(), tex.height(), color);
}


}  // namespace falcon
