// GameSession: the Nether portal (NetherPortalBlock; its shape and place are world/portal_shape.hpp), the way into the End, and the arrival in a new dimension.
#include "falcon/game/game_session.hpp"

#include "falcon/render/hand_renderer.hpp"
#include "falcon/util/log.hpp"
#include "falcon/worldgen/overworld_generator.hpp"
#include "falcon/ui/gui_graphics.hpp"
#include "falcon/world/mob.hpp"
#include "falcon/world/player.hpp"

#include <cstdlib>
#include <cstring>
#include <utility>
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

const PortalShapes& GameSession::portals() const {
    if (!portals_) portals_.emplace(*registry_);
    return *portals_;
}

PortalShapes::BlockAt GameSession::blockReader() const {
    return [&level = renderer_.level()](int x, int y, int z) { return level.block(x, y, z); };
}

// BaseFireBlock.isPortal: fire may be put against the frame of an unlit portal, where nothing else would hold it.
bool GameSession::fireLightsPortal(int x, int y, int z) const {
    if (remote_ || dimension_ == 2 || !registry_->isAir(renderer_.level().block(x, y, z))) return false;
    static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    const bool beside = std::any_of(std::begin(kDir), std::end(kDir), [&](const auto& d) { return portals().isFrame(renderer_.level().block(x + d[0], y + d[1], z + d[2])); });
    return beside && portals().unlitFrameAt(blockReader(), x, y, z).has_value();
}

// BaseFireBlock.onPlace: fire inside an empty frame fills it with portal.
bool GameSession::tryLightPortal(int x, int y, int z) {
    if (remote_ || dimension_ == 2) return false;
    const auto portal = registry_->find("nether_portal");
    const auto f = portal ? portals().unlitFrameAt(blockReader(), x, y, z) : std::nullopt;
    if (!f) return false;
    const int dx = f->axis == 0 ? 1 : 0, dz = 1 - dx;
    const Block lit = registry_->with(*portal, "axis", f->axis == 0 ? "x" : "z");
    portalEdit_ = true;
    for (int i = 0; i < f->width; ++i) {
        for (int j = 0; j < f->height; ++j) setBlock(f->x + i * dx, f->y + j, f->z + i * dz, lit);
    }
    portalEdit_ = false;
    return true;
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

std::optional<std::array<int, 3>> GameSession::playerInsideBlock(const char* name, double from, double to) const {
    const Aabb box = player_.boundingBox();
    constexpr double kIn = 1.0e-5;  // (touching a cell is not being in it)
    for (int bx = fl(box.minX + kIn); bx <= fl(box.maxX - kIn); ++bx) {
        for (int by = fl(box.minY + kIn); by <= fl(box.maxY - kIn); ++by) {
            for (int bz = fl(box.minZ + kIn); bz <= fl(box.maxZ - kIn); ++bz) {
                if (box.minY < by + to && box.maxY > by + from && isBlockNamed(renderer_.level().block(bx, by, bz), name)) return std::array<int, 3>{bx, by, bz};
            }
        }
    }
    return std::nullopt;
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
        // FALCON_TEST_HOLD_MB=holes: at the list's last command the free memory is left in pieces of 128 KB (a heap in holes, as after a long walk).
        static const bool holes = std::getenv("FALCON_TEST_HOLD_MB") != nullptr && std::strcmp(std::getenv("FALCON_TEST_HOLD_MB"), "holes") == 0;
        if (static bool made = false; holes && end == nullptr && !std::exchange(made, true)) {
            std::vector<void*> pieces;  // (malloc: operator new would let the Wii's reserve go)
            pieces.reserve(1024);
            while (pieces.size() < 1024) {
                void* const p = std::malloc(128 * 1024);
                if (p == nullptr) break;
                pieces.push_back(p);
            }
            for (std::size_t i = 0; i < pieces.size(); i += 2) std::free(pieces[i]);
        }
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
    const auto inNether = playerInsideBlock("nether_portal");
    const auto inEnd = inNether ? std::nullopt : playerInsideBlock("end_portal", 0.375, 0.75);  // (EndPortalBlock's shape: a thin sheet)
    const int delay = creative() ? std::atoi(gameRules_.count("players_nether_portal_creative_delay") ? gameRules_.at("players_nether_portal_creative_delay").c_str() : "0")
                                 : std::atoi(gameRules_.count("players_nether_portal_default_delay") ? gameRules_.at("players_nether_portal_default_delay").c_str() : "80");
    // LocalPlayer.handlePortalTransitionEffect: the view turns purple and sways while in a nether portal, whatever the time it takes.
    const auto effect = [&](bool on) {
        portalOverlayO_ = portalOverlay_;
        if (on && portalOverlay_ <= 0.0f) playWorldSound("block.portal.trigger", SoundSource::Players, 0.25f, randomFloat() * 0.4f + 0.8f);
        portalOverlay_ = std::clamp(portalOverlay_ + (on ? 0.0125f : -0.05f), 0.0f, 1.0f);
    };
    if (!inNether && !inEnd) {
        if (portalWait_ > 0) --portalWait_;
        portalTicks_ = std::max(0, portalTicks_ - 4);
        effect(false);
        return;
    }
    if (portalWait_ > 0) {  // (just arrived: it does not work again until the player has been out of it for half a second)
        portalWait_ = kPortalWait;
        portalTicks_ = std::max(0, portalTicks_ - 4);
        effect(false);
        return;
    }
    effect(inNether.has_value());
    if (inNether && portalTicks_++ < std::max(0, delay) && mount_ == 0) return;  // (a mount waits for nothing, and takes its rider along)
    portalWait_ = kPortalWait;
    mountComes_ = true;
    if (inEnd) {
        if (dimension_ == 2) {  // the way home
            returnFromEnd();
        } else {
            travelTo(2, 100.5, 49.0, 0.5, true);
            playWorldSound("block.portal.travel", SoundSource::Players, 0.25f, randomFloat() * 0.4f + 0.8f);
        }
    } else if (const int target = dimension_ == 1 ? 0 : 1; target == 0 || gameRuleOn("allow_entering_nether_using_portals")) {
        const auto [nx, nz] = portalTarget(player_.x, player_.z, target);
        if (target == 1) netherFrom_ = std::array<double, 3>{player_.x, player_.y, player_.z};
        else if (netherFrom_) {  // (NetherTravelTrigger: from where they went in to where they come out)
            AdvancementContext c;
            c.number("distance.horizontal", std::hypot(nx - (*netherFrom_)[0], nz - (*netherFrom_)[2]));
            advancementEvent("nether_travel", std::move(c));
            netherFrom_.reset();
        }
        const PortalShapes::Frame from = portals().sheetAt(blockReader(), (*inNether)[0], (*inNether)[1], (*inNether)[2]);
        const Aabb box = player_.boundingBox();
        portalFrom_ = {from.axis, PortalShapes::placeIn(from, player_.x, player_.y, player_.z, box.maxX - box.minX, box.maxY - box.minY)};
        portalFrom_.place.front = 0.0;  // (LivingEntity: in the middle of the portal's depth)
        const std::array<double, 3> speed = {player_.vx, player_.vy, player_.vz};
        travelTo(target, nx, player_.y, nz, true);
        portalFrom_.speed = speed;
        playWorldSound("block.portal.travel", SoundSource::Players, 0.25f, randomFloat() * 0.4f + 0.8f);
    }
    mountComes_ = false;
}

// Where a portal leads (NetherPortalBlock.getPortalDestination): eight blocks out here are one in the Nether, and nothing past the border.
std::array<double, 2> GameSession::portalTarget(double x, double z, int dimension) const {
    const double scale = rules().scale / dims_[static_cast<std::size_t>(dimension)].rules.scale;
    return {std::clamp(x * scale, border_.minX(), border_.maxX() - 1.0e-5), std::clamp(z * scale, border_.minZ(), border_.maxZ() - 1.0e-5)};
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
            pipeline->groundHeights(chunkOf(fl(x)), chunkOf(fl(z)), heights);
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

// PortalForcer.findClosestPortalPosition: the portal block nearest to the point, up and down counted too, in the square round it (16 blocks in
// the Nether, 128 in the Overworld); the lower of two as near. A portal is only ever one that was lit, so the world's edits know them all
// without their chunks being in (the game's PoiManager).
std::optional<std::array<int, 3>> GameSession::closestPortal(const WorldEdits& edits, double x, double y, double z, int dimension) const {
    const std::array<int, 3> from = {fl(x), fl(y), fl(z)};
    std::optional<std::array<int, 3>> found;
    double best = 0.0;
    const int reach = dimension == 1 ? 16 : 128;
    std::set<std::array<int, 3>> theirs;  // (a world of the game's: those in its files, as far as nothing was built over them)
    if (const auto& game = dims_[static_cast<std::size_t>(dimension)].game)
        for (const auto& p : game->portalsNear(from[0], from[2], reach)) theirs.insert(p);
    const auto look = [&](int bx, int by, int bz) {
        if (!border_.inside(bx, bz)) return;
        const double dx = bx - from[0], dy = by - from[1], dz = bz - from[2], d = dx * dx + dy * dy + dz * dz;
        if (found && (d > best || (d == best && std::array{by, bx, bz} >= std::array{(*found)[1], (*found)[0], (*found)[2]}))) return;
        best = d;
        found = {bx, by, bz};
    };
    edits.forEachNear(from[0], from[2], reach, [&](int bx, int by, int bz, Block b) {
        theirs.erase({bx, by, bz});
        if (portals().isPortal(b)) look(bx, by, bz);
    });
    for (const auto& [bx, by, bz] : theirs) look(bx, by, bz);
    return found;
}

// EnderEyeItem: twelve end portal frames in a ring round a 3 by 3 square, every one with its eye in, and the square fills with the portal into the End.
void GameSession::tryActivateEndPortal(int x, int y, int z) {
    const auto portal = registry_->find("end_portal");
    if (!portal) return;
    const Level& level = renderer_.level();
    const auto filledFrame = [&](int px, int pz, const char* facing) {  // (every frame looks at the middle)
        const Block b = level.block(px, y, pz);
        return isBlockNamed(b, "end_portal_frame") && registry_->get(b, "eye") == "true" && registry_->get(b, "facing") == facing;
    };
    for (int cx = x - 3; cx <= x + 3; ++cx) {
        for (int cz = z - 3; cz <= z + 3; ++cz) {
            bool ring = true;
            for (int i = -1; i <= 1 && ring; ++i) {
                ring = filledFrame(cx + 2, cz + i, "west") && filledFrame(cx - 2, cz + i, "east") && filledFrame(cx + i, cz + 2, "north") && filledFrame(cx + i, cz - 2, "south");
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

// PortalForcer.createPortal: a new portal at the best place near the point, in the plane of the one it is the other end of.
std::optional<PortalShapes::Frame> GameSession::createPortalAt(double x, double y, double z, int axis) {
    const Level& level = renderer_.level();
    PortalShapes::Room room;
    room.minY = std::max(rules().minY, kMinY);
    room.top = std::min(kMaxY, rules().minY + rules().logicalHeight) - 1;  // (the Nether: not over its roof)
    room.allowed = [&](int bx, int bz) { return level.isLoaded(bx, bz) && border_.inside(bx, bz); };
    const auto site = portals().findSite(blockReader(), {fl(x), fl(y), fl(z)}, axis, room);
    if (!site) return std::nullopt;
    portalEdit_ = true;
    portals().build(*site, [this](int bx, int by, int bz, Block b) { setBlock(bx, by, bz, b); });
    portalEdit_ = false;
    falcon::log::line("a new portal at %d %d %d%s\n", site->frame.x, site->frame.y, site->frame.z, site->platform ? " on a platform of its own" : "");
    return site->frame;
}

// NetherPortalBlock.getExitPortal and createDimensionTransition: out of the portal there, or out of a new one, at the same place in its
// opening as they went in, still walking and looking the way they were (turned with the portal when it stands the other way).
void GameSession::arriveByPortal() {
    const std::optional<std::array<int, 3>> known = closestPortal(*edits_, arrival_.x, arrival_.y, arrival_.z, dimension_);
    std::optional<PortalShapes::Frame> exit;
    if (known && portals().isPortal(renderer_.level().block((*known)[0], (*known)[1], (*known)[2]))) exit = portals().sheetAt(blockReader(), (*known)[0], (*known)[1], (*known)[2]);
    else exit = createPortalAt(arrival_.x, arrival_.y, arrival_.z, portalFrom_.axis);
    portalWait_ = kPortalWait;
    if (!exit) return liftOutOfBlocks();
    const Aabb box = player_.boundingBox();
    const double width = box.maxX - box.minX, height = box.maxY - box.minY;
    const std::array<double, 3> at = PortalShapes::positionOf(*exit, portalFrom_.place, width, height);
    player_.setPosition(at[0], at[1], at[2]);
    // PortalShape.findCollisionFreePosition: something in the way moves them by up to a block. ponytail: the middle of the opening, then up in
    // steps; the game finds the nearest free point. With none they stay where they came out.
    if (aabbCollides(renderer_.level(), player_.boundingBox())) {
        const std::array<double, 3> middle = PortalShapes::positionOf(*exit, {}, width, height);
        for (int i = 0; i <= 8 && aabbCollides(renderer_.level(), player_.boundingBox()); ++i) player_.setPosition(middle[0], middle[1] + i * 0.125, middle[2]);
        if (aabbCollides(renderer_.level(), player_.boundingBox())) player_.setPosition(at[0], at[1], at[2]);
    }
    player_.vx = portalFrom_.speed[0], player_.vy = portalFrom_.speed[1], player_.vz = portalFrom_.speed[2];
    if (exit->axis != portalFrom_.axis) {
        player_.yaw += 90.0f, player_.yawO += 90.0f;
        player_.vx = -portalFrom_.speed[2], player_.vz = portalFrom_.speed[0];
    }
    falcon::log::line("out of the portal at %d %d %d (%dx%d, along %s%s), standing at %.2f %.2f %.2f\n", exit->x, exit->y, exit->z, exit->width, exit->height, exit->axis == 0 ? "x" : "z",
                      known ? "" : ", new", player_.x, player_.y, player_.z);
    portalFrom_ = {};
}

// EndPlatformFeature.createEndPlatform: an obsidian floor of five by five with three blocks of room above it, at the End's spawn point (what was
// there breaks and drops), and the player on it facing west.
void GameSession::placeEndPlatform() {
    const auto obsidian = registry_->find("obsidian");
    if (!obsidian) return;
    for (int dz = -2; dz <= 2; ++dz) {
        for (int dx = -2; dx <= 2; ++dx) {
            for (int dy = -1; dy <= 2; ++dy) {
                const Block want = dy < 0 ? *obsidian : Block::Air, b = renderer_.level().block(100 + dx, 49 + dy, dz);
                if (b == want) continue;
                if (!registry_->isAir(b)) popOff(100 + dx, 49 + dy, dz, b);
                setBlock(100 + dx, 49 + dy, dz, want);
            }
        }
    }
    player_.setPosition(100.5, 49.0, 0.5);
    player_.yaw = player_.yawO = 90.0f;
    player_.vx = player_.vy = player_.vz = 0.0;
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
std::optional<std::array<double, 3>> GameSession::travellerPlace(Traveller& t) {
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
    if (t.way == Traveller::Platform) return loadedRound(100, 0) ? std::optional<std::array<double, 3>>({100.5, 50.0, 0.5}) : std::nullopt;  // (the player came in over it: it is there)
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
    PortalShapes::Frame frame;
    if (const auto nearest = closestPortal(*edits_, t.x, t.y, t.z, dimension_)) {
        const auto [x, y, z] = *nearest;
        if (!loadedRound(x, z)) return std::nullopt;
        frame = portals().sheetAt(blockReader(), x, y, z);
    } else {
        if (!loadedRound(fl(t.x), fl(t.z))) return std::nullopt;
        const auto made = createPortalAt(t.x, t.y, t.z, t.axis);
        if (!made) return std::nullopt;
        frame = *made;
    }
    t.turned = frame.axis != t.axis;
    return PortalShapes::positionOf(frame, t.place, t.width, t.height);
}

// Entity.handlePortal for everything but the player: at once (no wait), then not again for 300 ticks, counted from when it is last in one.
void GameSession::tickTravellers() {
    const Level& level = renderer_.level();
    const int nether = registry_->findBlock("nether_portal").value_or(-1), end = registry_->findBlock("end_portal").value_or(-1), gateway = registry_->findBlock("end_gateway").value_or(-1);
    // ponytail: 128 may wait on the other sides at once; the rest stay on this one until there is room.
    const auto way = [&](double x, double y, double z, double width, double height, int& wait) -> std::optional<Traveller> {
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
            t.dimension = dimension_ == 1 ? 0 : 1;
            const auto [tx, tz] = portalTarget(x, z, t.dimension);
            t.x = tx, t.y = y, t.z = tz;
            const PortalShapes::Frame from = portals().sheetAt(blockReader(), fl(x), fl(y + 0.1), fl(z));
            t.axis = from.axis, t.width = width, t.height = height;
            t.place = PortalShapes::placeIn(from, x, y, z, width, height);
        } else if (kind == end) {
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
        std::optional<Traveller> t = way(e.x, e.y, e.z, ItemEntity::kSize, ItemEntity::kSize, e.portalWait);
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
            t->speed = {e.vx, e.vy, e.vz};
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
            if (auto t = way(m.x, m.y, m.z, m.width, m.height, m.portalWait)) {
                t->place.front = 0.0;  // (LivingEntity: in the middle of the portal's depth)
                leaving.emplace_back(m.id, std::move(*t));
            }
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
            ItemEntity& e = itemEntities_.spawn(t.stack, t.x, t.y, t.z, t.turned ? -t.speed[2] : t.speed[0], t.speed[1], t.turned ? t.speed[0] : t.speed[2], 10, randomFloat() * 6.2831855f);
            e.age = t.age;
            e.portalWait = 300;
        } else if (mobSim_) {
            const int id = mobSim_->bring(t.mobs, t.x, t.y, t.z);
            if (Mob* m = t.turned ? mobSim_->find(id) : nullptr) m->yaw += 90.0f;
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
        n.put("axis", num(t.axis)).put("along", num(std::lround(t.place.along * 1000.0))).put("up", num(std::lround(t.place.up * 1000.0)));
        n.put("width", num(std::lround(t.width * 1000.0))).put("height", num(std::lround(t.height * 1000.0)));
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
        t.axis = n.getInt("axis") == 1 ? 1 : 0;
        if (n.get("along") != nullptr) {  // (not in a save from before 0.12.0)
            t.place = {static_cast<double>(n.getInt("along")) / 1000.0, static_cast<double>(n.getInt("up")) / 1000.0, 0.0};
            t.width = static_cast<double>(n.getInt("width")) / 1000.0, t.height = static_cast<double>(n.getInt("height")) / 1000.0;
        }
        if (const NbtTag* stack = n.get("stack")) t.stack = stackFromNbt(*stack);
        if (const NbtTag* mobs = n.get("mobs")) t.mobs = *mobs;
        if (!t.stack.isEmpty() || !t.mobs.items.empty()) travellers_.push_back(std::move(t));
    }
}

// Out of the End by its exit portal (EndPortalBlock.getPortalDestination): to where the player would respawn, their bed or anchor or the spawn.
void GameSession::returnFromEnd() {
    if (!seenCredits_) seenCredits_ = creditsRequested_ = true;  // (the poem plays over the way home)
    goToRespawnPoint(false);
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
