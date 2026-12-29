// GameSession: the dimensions. The Overworld, the Nether and the End each have a generator, the blocks the player changed in them, the items, mobs and containers that are in them, and a
// file of their own; the player is in one of them at a time, and travelling to another puts the loading screen up while its chunks are made.
#include "falcon/util/slow_part.hpp"
#include "falcon/game/game_session.hpp"
#include "falcon/util/log.hpp"
#include "game_session_internal.hpp"

#include "falcon/render/hand_renderer.hpp"
#include "falcon/world/nether_decoration.hpp"
#include "falcon/world/world_save.hpp"
#include "falcon/world/flat_settings.hpp"
#include "falcon/world/terrain.hpp"
#include "falcon/assets/data_packs.hpp"

#include <nlohmann/json.hpp>
#include "falcon/worldgen/underground.hpp"
#include "falcon/worldgen/overworld_generator.hpp"

#include <new>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>

namespace falcon {
namespace {
constexpr const char* kSection = "\xC2\xA7";
}  // namespace

const worldgen::OverworldGenerator* GameSession::activeGenerator() const { return dims_[static_cast<std::size_t>(dimension_)].generator.get(); }

void GameSession::setUpDimensions() {
    const std::vector<std::string> packs = packDimensions(dataRoot_);
    dimensionIds_ = worldDimensions(savePath_.parent_path(), packs);
    dims_.resize(dimensionIds_.size());
    for (std::size_t i = 0; i < dims_.size(); ++i) {
        dims_[i].present = i < 3 || std::find(packs.begin(), packs.end(), dimensionIds_[i]) != packs.end();
        if (dims_[i].present) dims_[i].rules = dimensionRules(dataRoot_, dimensionIds_[i]);
    }
}

int GameSession::dimensionIndex(std::string_view name) const {
    const std::string full = name.find(':') == std::string_view::npos ? "minecraft:" + std::string(name) : std::string(name);
    for (std::size_t i = 0; i < dimensionIds_.size(); ++i)
        if (dimensionIds_[i] == full && dims_[i].present) return static_cast<int>(i);
    return -1;
}

std::filesystem::path GameSession::dimensionSavePath(int dimension) const {
    if (dimension > 2) {  // (where the game keeps a dimension's chunks: dimensions/<namespace>/<path>)
        const std::string& id = dimensionId(dimension);
        const std::size_t colon = id.find(':');
        return savePath_.parent_path() / "dimensions" / id.substr(0, colon) / id.substr(colon + 1) / "falcon_save.dat";
    }
    return savePath_.parent_path() / (dimension == 1 ? "falcon_save_nether.dat" : "falcon_save_end.dat");
}

// The generator, the decoration and the edits of a dimension, made the first time it is needed. False when the game's data for it cannot be read.
bool GameSession::prepareDimension(int dimension) {
    DimensionState& dim = dims_[static_cast<std::size_t>(dimension)];
    if (dim.generator || dim.makeChunk) return true;
    if (dimension > 2) return preparePackDimension(dimension);
    worldgen::GeneratorOptions options;
    options.noiseSettings = dimension == 1 ? "minecraft:nether" : "minecraft:end";
    options.biomePreset = dimension == 1 ? "minecraft:nether" : "minecraft:the_end";
    std::string error;
    std::unique_ptr<worldgen::OverworldGenerator> generator;
    if (worldgen::applyPackDimension(dataRoot_ / "data" / "minecraft", dimension == 1 ? "the_nether" : "the_end", options, error)) {
        generator = worldgen::OverworldGenerator::create(dataRoot_, *registry_, info_.seed, error, options);
    }
    if (!generator) {
        falcon::log::line("the %s could not be made (%s)\n", dimension == 1 ? "Nether" : "End", error.c_str());
        return false;
    }
    if (std::getenv("FALCON_OLD_DECORATION") == nullptr) {  // the game's own features and structures (world/world_pipeline.hpp)
        std::string pipelineError;
        auto pipeline = WorldPipeline::create(*generator, *registry_, dataRoot_, services_.gameDir / "falcon_cache", info_.seed, pipelineError, info_.neighbours);
        if (pipeline) {
            dim.pipeline = pipeline;
            dim.game = gameChunksOf(dimension, &generator->biomes());
            dim.makeChunk = withLoot(dimension, [pipeline](int x, int z, worldgen::ChunkExtras& extras) { return pipeline->generate(x, z, extras); });
        } else {
            falcon::log::line("the %s's features could not be read (%s): using the old decoration\n", dimension == 1 ? "Nether" : "End", pipelineError.c_str());
        }
    }
    if (!dim.pipeline) {  // (the pipeline brings its own carvers)
        auto carvers = std::make_shared<const worldgen::Underground>(*registry_, info_.seed, false);
        carvers->attach(*generator, carvers);
    }
    dim.generator = std::move(generator);
    const worldgen::OverworldGenerator* self = dim.generator.get();
    auto decoration = std::make_shared<const NetherDecorator>(*self, *registry_, info_.seed, dimension);
    dim.decorate = [decoration](Chunk& chunk, int cx, int cz, const worldgen::ChunkExtras& extras) { decoration->decorate(chunk, cx, cz, extras); };
    dim.edits = std::make_shared<WorldEdits>();
    dim.edits->nameBiomes(worldgen::biomeNamesOf(self->biomes()));
    readDimension(dimension);
    return true;
}

// What the player left in a dimension before.
void GameSession::readDimension(int dimension) {
    DimensionState& dim = dims_[static_cast<std::size_t>(dimension)];
    // What the player left there before.
    WorldSave saved;
    std::string readError;
    if (info_.keepsSave() && readWorldSave(dimensionSavePath(dimension), saved, *dim.edits, *registry_, readError)) {
        dim.items = std::move(saved.items);
        dim.containers = std::move(saved.containers);
        dim.mobs = std::move(saved.mobs);
        if (dim.game) dim.game->takenFromNbt(saved.taken), dim.game->entitiesTakenFromNbt(saved.takenMobs);
    }
}

// A data pack's own dimension: its file's generator, "minecraft:noise" (named noise settings, any biome source the Overworld takes)
// or "minecraft:flat". ponytail: no other generator, and no noise settings written out inside the dimension file.
bool GameSession::preparePackDimension(int dimension) {
    DimensionState& dim = dims_[static_cast<std::size_t>(dimension)];
    const std::string id = dimensionId(dimension);
    const std::filesystem::path minecraft = dataRoot_ / "data" / "minecraft";
    std::istringstream in = datapacks::open(datapacks::in(minecraft / "dimension", id));
    const nlohmann::json file = in ? nlohmann::json::parse(in, nullptr, false) : nlohmann::json();
    const nlohmann::json made = file.is_object() ? file.value("generator", nlohmann::json::object()) : nlohmann::json::object();
    const std::string kind = made.value("type", std::string());
    std::string error = "its generator is not noise or flat";
    std::unique_ptr<worldgen::OverworldGenerator> generator;
    if (kind == "minecraft:flat") {
        const nlohmann::json settings = made.value("settings", nlohmann::json::object());
        std::string text;
        for (const nlohmann::json& layer : settings.value("layers", nlohmann::json::array()))
            text += (text.empty() ? "" : ",") + std::to_string(layer.value("height", 1)) + "*" + layer.value("block", std::string("minecraft:air"));
        auto flat = std::make_shared<FlatSettings>(FlatSettings::parse(text + ";" + settings.value("biome", std::string("minecraft:plains")), [this](const std::string& block) { return registry_->find(block).has_value(); }));
        auto biomes = worldgen::BiomeRegistry::load(minecraft / "worldgen" / "biome", error);
        if (biomes) {
            const worldgen::BiomeId biome = biomes->find(flat->biome);
            auto grid = std::make_shared<BiomeGrid>();
            grid->ids.fill(static_cast<std::uint8_t>(biome == worldgen::kNoBiome ? 0 : biome));
            auto terrain = std::make_shared<const TerrainGenerator>(info_.seed, TerrainStyle::Flat, flat.get(), std::move(grid));
            // ponytail: a biome's own colour is taken for a flat dimension, which has one; a noise one keeps its type's.
            if (const auto own = biomeAmbientColor(dataRoot_, flat->biome)) dim.rules.ambientColor = own;
            dim.flatBiomes = biomes, dim.flatBiome = biome == worldgen::kNoBiome ? 0 : biome;
            dim.game = gameChunksOf(dimension, biomes.get());
            dim.makeChunk = withLoot(dimension, [terrain, flat, biomes](int x, int z, worldgen::ChunkExtras&) { return terrain->generate(x, z); });
            dim.edits = std::make_shared<WorldEdits>();
            dim.edits->nameBiomes(worldgen::biomeNamesOf(*biomes));
            readDimension(dimension);
            return true;
        }
    } else if (kind == "minecraft:noise") {
        worldgen::GeneratorOptions options;
        if (worldgen::applyPackDimension(minecraft, id, options, error)) generator = worldgen::OverworldGenerator::create(dataRoot_, *registry_, info_.seed, error, options);
    }
    if (!generator) {
        falcon::log::line("the dimension %s could not be made (%s)\n", id.c_str(), error.c_str());
        return false;
    }
    auto pipeline = WorldPipeline::create(*generator, *registry_, dataRoot_, services_.gameDir / "falcon_cache", info_.seed, error, info_.neighbours);
    if (pipeline) {
        dim.pipeline = pipeline;
        dim.game = gameChunksOf(dimension, &generator->biomes());
        dim.makeChunk = withLoot(dimension, [pipeline](int x, int z, worldgen::ChunkExtras& extras) { return pipeline->generate(x, z, extras); });
    } else {
        falcon::log::line("the features of %s could not be read (%s): bare terrain\n", id.c_str(), error.c_str());
    }
    dim.generator = std::move(generator);
    dim.edits = std::make_shared<WorldEdits>();
    dim.edits->nameBiomes(worldgen::biomeNamesOf(dim.generator->biomes()));
    readDimension(dimension);
    return true;
}

// What is lying, walking and stored in the dimension the player is in, put away with its dimension.
void GameSession::stashDimension() {
    DimensionState& dim = dims_[static_cast<std::size_t>(dimension_)];
    poiIndex_.clear();  // (the villagers' index is of this dimension's blocks)
    dim.items = itemEntities_.items();
    for (const ItemEntity& m : markers_) {
        if (!m.gone()) dim.items.push_back(m);
    }
    if (mobSim_) {  // the player's thrown tridents are kept as items lying where they are (ponytail: not as tridents in flight or stuck)
        for (const Projectile& p : mobSim_->projectiles()) {
            if (p.item.isEmpty() || !p.pickup || p.age > 100000) continue;
            ItemEntity e;
            e.stack = p.item;
            e.x = e.xo = p.x;
            e.y = e.yo = p.y;
            e.z = e.zo = p.z;
            e.pickupDelay = 0;
            dim.items.push_back(std::move(e));
        }
    }
    dim.containers = storages_.toNbt();
    if (mobSim_) dim.mobs = mobSim_->toNbt();
    if (!orbs_.orbs().empty()) {  // (Falcon keeps the dimension's XP orbs with its mobs)
        if (dim.mobs.type != NbtTag::Type::Compound) dim.mobs = NbtTag::compound();
        dim.mobs.put("XpOrbs", orbs_.toNbt());
    }
    if (NbtTag o = redstoneToNbt(); o.get("moving") != nullptr) {  // (and what its redstone was in the middle of)
        if (dim.mobs.type != NbtTag::Type::Compound) dim.mobs = NbtTag::compound();
        dim.mobs.put("PistonMoving", *o.get("moving"));
        dim.mobs.put("Redstone", *o.get("parts"));
        dim.mobs.put("BlockTicks", *o.get("ticks"));
    }
    if (!catalysts_.empty()) {
        if (dim.mobs.type != NbtTag::Type::Compound) dim.mobs = NbtTag::compound();
        dim.mobs.put("Catalysts", catalystsToNbt());
    }
    dim.visited = true;
}

// The blocks a piston is sliding, what the parts remember, and the block ticks still waiting (a repeater's delay, a button's release).
NbtTag GameSession::redstoneToNbt() const {
    NbtTag out = NbtTag::compound();
    if (!redstone_) return out;
    const auto num = [](int v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); };
    std::vector<NbtTag> ticks;
    blockTicks_.forEach([&](const TickQueue::Pos& p, TickQueue::Owner owner, int delay, int priority) {
        NbtTag t = NbtTag::compound();
        t.put("x", num(p[0])).put("y", num(p[1])).put("z", num(p[2])).put("t", num(delay)).put("p", num(priority)).put("owner", num(owner));
        ticks.push_back(std::move(t));
    });
    out.put("moving", redstone_->movingToNbt());
    out.put("parts", redstone_->toNbt());
    out.put("ticks", NbtTag::ofList(std::move(ticks)));
    return out;
}

void GameSession::redstoneFromNbt(const NbtTag* mobs) {
    if (!redstone_) return;
    const auto get = [&](const char* name) { return mobs != nullptr && mobs->type == NbtTag::Type::Compound ? mobs->get(name) : nullptr; };
    const NbtTag *moving = get("PistonMoving"), *parts = get("Redstone"), *ticks = get("BlockTicks");
    redstone_->movingFromNbt(moving != nullptr ? *moving : NbtTag::ofList({}));
    redstone_->fromNbt(parts != nullptr ? *parts : NbtTag::compound());
    if (ticks == nullptr) return;
    for (const NbtTag& t : ticks->items) {
        const TickQueue::Pos p{static_cast<int>(t.getInt("x")), static_cast<int>(t.getInt("y")), static_cast<int>(t.getInt("z"))};
        (void)blockTicks_.schedule(p, t.getInt("owner") == TickQueue::kPhysics ? TickQueue::kPhysics : TickQueue::kRedstone, static_cast<int>(t.getInt("t")), static_cast<int>(t.getInt("p")));
    }
}

void GameSession::travelTo(int dimension, double x, double y, double z, bool portal) {
    if (remote_ || trip_.pending || dimension < 0 || dimension >= static_cast<int>(dims_.size()) || !dims_[static_cast<std::size_t>(dimension)].present || (dimension == dimension_ && !arrival_.pending)) return;
    if (ready_ && dimension != dimension_) return bookTrip(dimension, x, y, z, portal);  // (the tick that asked goes on in the world it began in)
    if (dimension != dimension_) leaveForTrip();
    arrive(dimension, x, y, z, portal, readForTrip(dimension));
}

void GameSession::bookTrip(int dimension, double x, double y, double z, bool portal) {
    trip_.pending = true;
    trip_.dimension = dimension, trip_.portal = portal, trip_.x = x, trip_.y = y, trip_.z = z;
    ready_ = false;
    loadElapsed_ = 0.0;
    progress_ = smoothedProgress_ = 0.0f;
    portalTicks_ = 0;
    portalOverlay_ = 0.0f;
    portalWait_ = kPortalWait;
}

bool GameSession::tripUnderWay() {
    if (!trip_.pending) return false;
    if (!trip_.ready.valid()) {
        leaveForTrip();
        nextThreadMakesChunks(0);  // (a New 3DS: on the chunk workers' own core, which has nothing to do now)
        trip_.ready = std::async(std::launch::async, [this, dimension = trip_.dimension] {
            const SlowPart slow("travel: read");
            return readForTrip(dimension);
        });
    }
    if (trip_.ready.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return true;
    const bool prepared = trip_.ready.get();
    trip_.pending = false;
    arrive(trip_.dimension, trip_.x, trip_.y, trip_.z, trip_.portal, prepared);
    return true;
}

// The world being left goes before the next one's generator is made: both at once did not fit in the Wii's memory (going through a
// portal ended the game). Its chunks are made again (its caches from the card) if the trip fails or when the player comes back.
// (the workers stop first in any case: park() lets go of what they may be using)
void GameSession::leaveForTrip() {
    const SlowPart slow("travel: leave");
    { const SlowPart workers("leave: the workers"); renderer_.leaveDimension(); }
    const SlowPart park("leave: what is kept");
    if (const auto& leaving = dims_[static_cast<std::size_t>(dimension_)].pipeline) leaving->park();
}

bool GameSession::readForTrip(int dimension) {
    const bool fresh = !dims_[static_cast<std::size_t>(dimension)].generator && !dims_[static_cast<std::size_t>(dimension)].makeChunk;
    if (const auto& leaving = dims_[static_cast<std::size_t>(dimension_)].pipeline; leaving && dimension != dimension_) leaving->finishParking();
    try {
        if (dimension != 0 && !prepareDimension(dimension)) return false;
        if (dimension == dimension_) return true;
        // (the one left lets go of its structures, then this one reads its own again)
        if (const auto& leaving = dims_[static_cast<std::size_t>(dimension_)].pipeline) leaving->release();
        std::string wakeError;
        const auto& arriving = dims_[static_cast<std::size_t>(dimension)].pipeline;
        return !arriving || arriving->wake(wakeError);
    } catch (const std::bad_alloc&) {
        if (fresh) {  // (what was made of it so far)
            const DimensionRules rules = dims_[static_cast<std::size_t>(dimension)].rules;
            dims_[static_cast<std::size_t>(dimension)] = DimensionState{};
            dims_[static_cast<std::size_t>(dimension)].rules = rules;
        }
        return false;
    }
}

void GameSession::arrive(int dimension, double x, double y, double z, bool portal, bool prepared) {
    if (!prepared) {
        if (const auto& leaving = dims_[static_cast<std::size_t>(dimension_)].pipeline) leaving->settle();
        portalWait_ = kPortalWait;  // (not tried again every tick while the player stands in the portal: once they have stepped out)
        addChatMessage(std::string(kSection) + (dimension > 2 ? "cThat dimension could not be made (the log says why)" : "cThe game's data for that dimension cannot be read"));
        return;  // (the world left loads again)
    }
    if (dimension == dimension_) return;
    gatewayTrip_ = {};
    islandSearch_.reset();
    gatewayBeams_.clear();
    dragonRespawn_.reset();
    exitFrameChecked_ = false;
    if (mount_ != 0 && mountComes_) sendMount(dimension);
    mount_ = 0;
    stashDimension();
    if (const auto& game = dims_[static_cast<std::size_t>(dimension_)].game) {  // (chests still to be rolled: when the player is back)
        for (const auto& [l, waited] : pendingLoot_) game->giveBack({chunkOf(l.x), chunkOf(l.z)});
        pendingLoot_.clear();
    }
    dimension_ = dimension;
    DimensionState& dim = dims_[static_cast<std::size_t>(dimension)];
    itemEntities_.clear();
    markers_.clear();
    catalysts_.clear(), vibrations_.clear();  // (of the world that is left)
    orbs_.clear();
    blockTicks_.clear();  // (the ticks waiting were the old dimension's places)
    storages_.fromNbt(dim.containers);  // (a dimension not yet visited: none; the list is what stashDimension kept)
    wantHeadSkins();
    for (const ItemEntity& item : dim.items) placeKept(item);
    if (physics_) physics_->reset();
    fluids_.reset();
    lavaFluids_.reset();
    lavaFluids_.setUltrawarm(dim.rules.fastLava);  // (the Nether's lava flows fast and far)
    fluidTouched_.clear();
    if (mobSim_) {
        mobSim_->clear();
        if (dim.mobs.type == NbtTag::Type::Compound) mobSim_->fromNbt(dim.mobs);
    }
    if (const NbtTag* o = dim.mobs.type == NbtTag::Type::Compound ? dim.mobs.get("XpOrbs") : nullptr; o != nullptr) orbs_.fromNbt(*o);
    redstoneFromNbt(&dim.mobs);
    catalystsFromNbt(dim.mobs);
    WorldRenderer::DimensionWorld world;
    world.generator = dim.generator;
    world.decorator = dimension == 0 ? dim.decorator : nullptr;
    world.pipeline = dimension == 0 ? dim.pipeline : nullptr;
    world.decorate = dim.decorate;
    world.makeChunk = dim.makeChunk;
    world.edits = dim.edits;
    world.skylight = dim.rules.skylight;
    renderer_.enterDimension(std::move(world));
    renderer_.setEdits(dim.edits);
    edits_ = dim.edits;  // (the world's edits as far as the rest of the session goes: the debug screen, the saving)
    arrival_ = {true, dimension, portal, x, y, z};
    // Through a nether portal: the world is loaded round the portal at the other end, which may be far from the point itself.
    if (portal && dimension != 2) {
        if (const auto exit = closestPortal(*edits_, x, y, z, dimension)) x = (*exit)[0] + 0.5, y = (*exit)[1], z = (*exit)[2] + 0.5;
        // (under a roof: not over it; else anywhere the world goes, as /execute in ... tp may)
        y = std::clamp(y, dim.rules.ceiling ? dim.rules.minY + 1.0 : kMinY + 1.0, dim.rules.ceiling ? std::min(kMaxY, dim.rules.minY + dim.rules.logicalHeight) - 2.0 : kMaxY - 2.0);
    }
    if (!pinnedPose_) player_.setPosition(x, y, z);
    player_.vx = player_.vy = player_.vz = 0.0;
    player_.fallDistance = 0.0;
    // The loading screen, as the game puts up the "Loading terrain" screen on the way through a portal.
    ready_ = false;
    loadElapsed_ = 0.0;
    progress_ = smoothedProgress_ = 0.0f;
    renderer_.setActiveWorkers(loadWorkerCount());
    portalTicks_ = 0;
    portalWait_ = kPortalWait;
    fogSmoothSet_ = false;  // (the first fog of a dimension is the right one at once)
    falcon::log::line("travelling to %s at %.1f %.1f %.1f\n", dimensionId(dimension).c_str(), x, y, z);
}

// A teleport far from the loaded area (/tp): the loading screen holds the player, as the game waits for the chunks of a place it sends someone to, so that they do not fall through
// what has not been made yet.
void GameSession::holdForLoading() {
    if (remote_ || !ready_) return;
    const auto eye = player_.eye();
    if (renderer_.sectionReady(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(eye[1])), static_cast<int>(std::floor(player_.z)))) return;
    ready_ = false;
    loadElapsed_ = 0.0;
    progress_ = smoothedProgress_ = 0.0f;
    renderer_.setActiveWorkers(loadWorkerCount());
}

// The new area has loaded: the player is put where they belong (at the portal that is there, or one made for them; on the End's platform).
void GameSession::completeArrival() {
    if (!arrival_.pending) return;
    arrival_.pending = false;
    const int dimension = arrival_.dimension;
    if (dimension == 2 && arrival_.portal) {
        if (!pinnedPose_) placeEndPlatform();  // (a test's --cam keeps its place)
    } else if (arrival_.portal) {
        arriveByPortal();
    } else {  // arriving where the world says (the saved place, /execute in ...): out of the ground if it is inside it
        liftOutOfBlocks();
    }
    if (dimension == 2) startDragonFight();
}

// The sky the camera sees in the Nether and the End: no sun, no moon; a fog colour that comes from the biome in the Nether and is fixed in the End.
daycycle::Sky GameSession::dimensionSky(const Camera& cam) const {
    daycycle::Sky sky;
    sky.sunDir = {0.0f, 0.0f, 0.0f};
    sky.stars = 0.0f;
    sky.glow = {0.0f, 0.0f, 0.0f, 0.0f};
    sky.darkSteps = 0.0f;
    sky.cloud = {0.0f, 0.0f, 0.0f, 0.0f};  // (no clouds in either)
    if (skyDimension() == 1) {
        // The fog colour of a biome (its fog_color attribute), averaged over the biomes within sixteen blocks of the camera, and then eased towards over a couple of seconds, so
        // that walking from one biome into the next changes the colour of the air slowly, as the game's biome blend does, and not at the line between them.
        const auto colorOf = [](std::string_view biome) {
            if (biome == "minecraft:crimson_forest") return std::array<float, 3>{0.2f, 0.012f, 0.012f};
            if (biome == "minecraft:warped_forest") return std::array<float, 3>{0.102f, 0.02f, 0.102f};
            if (biome == "minecraft:soul_sand_valley") return std::array<float, 3>{0.106f, 0.278f, 0.278f};
            if (biome == "minecraft:basalt_deltas") return std::array<float, 3>{0.408f, 0.373f, 0.439f};
            return std::array<float, 3>{0.2f, 0.03f, 0.03f};  // #330808: the wastes
        };
        std::array<float, 3> target{0.2f, 0.03f, 0.03f};
        if (biomes() != nullptr) {
            std::array<double, 3> sum{0.0, 0.0, 0.0};
            int count = 0;
            for (int dz = -16; dz <= 16; dz += 16) {
                for (int dx = -16; dx <= 16; dx += 16) {
                    const std::array<float, 3> c = colorOf(biomeNameAt(static_cast<int>(std::floor(cam.x)) + dx, static_cast<int>(std::floor(cam.y)), static_cast<int>(std::floor(cam.z)) + dz));
                    for (std::size_t i = 0; i < 3; ++i) sum[i] += static_cast<double>(c[i]);
                    ++count;
                }
            }
            for (std::size_t i = 0; i < 3; ++i) target[i] = static_cast<float>(sum[i] / count);
        }
        const auto now = std::chrono::steady_clock::now();
        if (!fogSmoothSet_) {
            fogSmooth_ = target;
            fogSmoothSet_ = true;
        } else {
            const double seconds = std::clamp(std::chrono::duration<double>(now - fogSmoothAt_).count(), 0.0, 0.5);
            const float blend = static_cast<float>(1.0 - std::exp(-seconds / 2.0));
            for (std::size_t i = 0; i < 3; ++i) fogSmooth_[i] += (target[i] - fogSmooth_[i]) * blend;
        }
        fogSmoothAt_ = now;
        const std::array<float, 3> fog = fogSmooth_;
        sky.horizon = sky.zenith = fog;
        sky.skyLightFactor = 0.0f;
        sky.skyLightColor = {0.478f, 0.478f, 1.0f};  // #7a7aff
        sky.ambient = {0.188f, 0.157f, 0.129f};      // #302821
    } else {
        sky.horizon = {0.094f, 0.075f, 0.094f};  // #181318
        sky.zenith = {0.0f, 0.0f, 0.0f};
        sky.stars = 0.0f;
        sky.endSky = true;  // the sky shader draws the End's picture (environment/end_sky.png)
        sky.sunDir = {0.0f, 0.0f, 0.0f};
        sky.skyLightFactor = 0.0f;
        sky.skyLightColor = {0.675f, 0.376f, 0.804f};  // #ac60cd
        sky.ambient = {0.247f, 0.278f, 0.247f};        // #3f473f
        sky.sinAngle = 0.0f;
        sky.cosAngle = 1.0f;
    }
    if (!remote_ && rules().fogColor) {  // (a data pack's dimension type: its own air)
        sky.horizon = *rules().fogColor;
        sky.zenith = rules().skyColor.value_or(*rules().fogColor);
    }
    if (!remote_ && dimension_ > 2 && rules().sky != 0 && rules().ambientColor) sky.ambient = *rules().ambientColor;
    return sky;
}

}  // namespace falcon
