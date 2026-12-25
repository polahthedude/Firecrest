// GameSession: sculk sensors (SculkSensorBlock, VibrationSystem) hearing what goes on near them.
#include "falcon/game/game_session.hpp"
#include "falcon/world/vibrations.hpp"
#include "game_session_internal.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace falcon {

// A vibration at (x, y, z) (GameEvent: a block put or broken, a step, a shot landing): every inactive sensor within its range (8, a
// calibrated one 16) with no wool on the straight line between hears it and turns active, its power 15 less the distance over the range
// times 15 (at least 1), for 30 ticks, then cools down for 10; a comparator reads the frequency it last heard. A calibrated sensor given a
// signal from behind hears only that frequency. An amethyst block beside a sensor that goes off resonates: its sound and the same
// frequency sent on from there (AmethystBlock / SculkSensorBlock.tryResonateVibration). ponytail: heard at once (the game lets it travel a
// tick a block); the signal behind is read from that block itself; the sensors are looked for round the player once a second.
void GameSession::hearVibration(const Vibration& v) {
    const auto [x, y, z, frequency, anger, byPlayer] = v;
    // Warden.VibrationUser.canReceiveVibration: not a creative or spectator player. A mob's makes it go and look, no more (ponytail: the game's
    // warden is angry at mobs as well; Falcon's is only ever after the player).
    if (mobSim_ && anger > 0 && !(byPlayer && (info_.gameType == 1 || info_.gameType == 3))) mobSim_->hearVibration(x, y, z, byPlayer ? anger : 0);
    for (const auto& s : sculkSensors_) {
        const Block b = renderer_.level().block(s[0], s[1], s[2]);
        const std::string& name = registry_->type(b).name;
        if ((name != "sculk_sensor" && name != "calibrated_sculk_sensor") || registry_->get(b, "sculk_sensor_phase") != "inactive") continue;
        const double range = name == "calibrated_sculk_sensor" ? 16.0 : 8.0;
        const double cx = s[0] + 0.5, cy = s[1] + 0.5, cz = s[2] + 0.5;
        const double d = std::sqrt((cx - x) * (cx - x) + (cy - y) * (cy - y) + (cz - z) * (cz - z));
        if (d > range || d < 0.5) continue;
        bool muffled = false;  // (#occludes_vibration_signals: the wools)
        const int steps = static_cast<int>(d * 2.0);
        for (int i = 1; i < steps && !muffled; ++i) {
            const double t = static_cast<double>(i) / steps;
            const Block on = renderer_.level().block(static_cast<int>(std::floor(x + (cx - x) * t)), static_cast<int>(std::floor(y + (cy - y) * t)), static_cast<int>(std::floor(z + (cz - z) * t)));
            muffled = blockTags_ ? blockTags_->contains("occludes_vibration_signals", registry_->state(on).block) : registry_->type(on).name.ends_with("_wool");
        }
        if (muffled) continue;
        if (name == "calibrated_sculk_sensor") {  // CalibratedSculkSensorBlock.getBackSignal: the block behind it (its facing's way)
            const std::string_view f = registry_->get(b, "facing");
            const int bx = s[0] + (f == "east" ? 1 : f == "west" ? -1 : 0), bz = s[2] + (f == "south" ? 1 : f == "north" ? -1 : 0);
            const Block back = renderer_.level().block(bx, s[1], bz);
            const std::string& bn = registry_->type(back).name;
            int input = bn == "redstone_block" ? 15 : registry_->get(back, "powered") == "true" ? 15 : 0;
            if (const std::string_view p = registry_->get(back, "power"); !p.empty() && bn != "calibrated_sculk_sensor" && bn != "sculk_sensor") input = std::max(input, std::atoi(std::string(p).c_str()));
            if (input > 0 && input != frequency) continue;
        }
        sculkFrequency_[{s[0], s[1], s[2]}] = frequency;
        const int power = std::max(1, 15 - static_cast<int>(std::floor(d / range * 15.0)));
        setBlock(s[0], s[1], s[2], registry_->with(registry_->with(b, "sculk_sensor_phase", "active"), "power", std::to_string(power)));
        sculkTimers_.push_back({s[0], s[1], s[2], 30});
        const std::array<double, 3> at = {cx, cy, cz};
        playWorldSound("block.sculk_sensor.clicking", SoundSource::Blocks, 1.0f, randomFloat() * 0.2f + 0.8f, &at);
        if (redstone_) redstone_->blockChanged(s[0], s[1], s[2]);  // (a comparator reads the frequency again)
        static constexpr int kSides[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
        for (const auto& d6 : kSides) {  // amethyst beside it resonates and passes the frequency on
            const int ax = s[0] + d6[0], ay = s[1] + d6[1], az = s[2] + d6[2];
            if (registry_->type(renderer_.level().block(ax, ay, az)).name != "amethyst_block") continue;
            const std::array<double, 3> am = {ax + 0.5, ay + 0.5, az + 0.5};
            playWorldSound("block.amethyst_block.resonate", SoundSource::Blocks, 1.0f, 1.0f, &am);
            vibration(am[0], am[1], am[2], frequency, 0, byPlayer);
        }
        // GameEvent.SCULK_SENSOR_TENDRILS_CLICKING: the shriekers within 8 of the sensor hear it, if the player set it off (tryGetPlayer).
        if (!byPlayer) continue;
        for (const auto& k : shriekers_) {
            const double ex = k[0] - s[0], ey = k[1] - s[1], ez = k[2] - s[2];
            if (ex * ex + ey * ey + ez * ez <= 64.0) shriek(k[0], k[1], k[2]);
        }
    }
}

void GameSession::vibration(double x, double y, double z, int frequency, int anger, bool byPlayer) {
    if (remote_ || !sculkEars_ || frequency <= 0 || vibrations_.size() >= 64) return;
    vibrations_.push_back({x, y, z, frequency, anger, byPlayer});
}

bool GameSession::dampensVibrations(Block b) const { return blockTags_ && blockTags_->contains("dampens_vibrations", registry_->state(b).block); }

// The game event of a sound that is played (every sound comes through startWorldSound), at its place or the player's feet.
void GameSession::soundVibration(const std::string& event, SoundSource source, float pitch, const std::array<double, 3>* at) {
    const SoundVibration heard = vibrationOfSound(event, pitch);
    const bool byPlayer = heard.ofPlayer && (at == nullptr || source == SoundSource::Players || byHand_);
    if (heard.frequency == 0 || (heard.quietSneaking && byPlayer && player_.sneaking)) return;
    const std::array<double, 3> where = at != nullptr ? *at : std::array<double, 3>{player_.x, player_.y, player_.z};
    if (heard.frequency == 1 && dampensVibrations(renderer_.level().block(static_cast<int>(std::floor(where[0])), static_cast<int>(std::floor(where[1] - 0.2)), static_cast<int>(std::floor(where[2]))))) return;
    vibration(where[0], where[1], where[2], heard.frequency, 35, byPlayer);
}

// SculkCatalystBlockEntity's listener: something died within 8 blocks of a catalyst. The nearest one blooms (8 ticks) and its spreader takes
// the experience as charges of 1000 at most, starting half a block above where it died.
bool GameSession::catalystTakes(int points, double x, double y, double z) {
    const int block = registry_->findBlock("sculk_catalyst").value_or(-1);
    if (remote_ || block < 0) return false;
    const int bx = static_cast<int>(std::floor(x)), by = static_cast<int>(std::floor(y)), bz = static_cast<int>(std::floor(z));
    std::optional<std::array<int, 3>> nearest;
    double best = 1.0e9;
    renderer_.level().find(bx - 8, by - 8, bz - 8, bx + 8, by + 8, bz + 8, [&](Block b) { return static_cast<int>(registry_->state(b).block) == block; },
                           [&](int cx, int cy, int cz, Block) {
                               if ((cx - bx) * (cx - bx) + (cy - by) * (cy - by) + (cz - bz) * (cz - bz) > 64) return;
                               const double dx = cx + 0.5 - x, dy = cy + 0.5 - y, dz = cz + 0.5 - z, d = dx * dx + dy * dy + dz * dz;
                               if (d < best) best = d, nearest = {cx, cy, cz};
                           });
    if (!nearest) return false;
    auto it = std::find_if(catalysts_.begin(), catalysts_.end(), [&](const Catalyst& c) { return c.pos == *nearest; });
    if (it == catalysts_.end()) it = catalysts_.insert(catalysts_.end(), Catalyst{*nearest, 0, {}});
    for (int left = points; left > 0 && it->cursors.size() < 32; left -= 1000) {
        SculkCursor c;
        c.pos = {bx, static_cast<int>(std::floor(y + 0.5)), bz};
        c.charge = std::min(left, 1000);
        it->cursors.push_back(std::move(c));
    }
    it->bloom = 8;
    setBlock((*nearest)[0], (*nearest)[1], (*nearest)[2], registry_->with(renderer_.level().block((*nearest)[0], (*nearest)[1], (*nearest)[2]), "bloom", "true"));
    const std::array<double, 3> at = {(*nearest)[0] + 0.5, (*nearest)[1] + 0.5, (*nearest)[2] + 0.5};
    playWorldSound("block.sculk_catalyst.bloom", SoundSource::Blocks, 2.0f, 0.6f + randomFloat() * 0.4f, &at);
    for (int i = 0; i < 2; ++i) (void)particles_.generic("sculk_soul", at[0] + (randomFloat() - 0.5f) * 0.4, at[1] + 0.65, at[2] + (randomFloat() - 0.5f) * 0.4, 0.0, 0.05, 0.0);
    return true;
}

// SculkSpreader.save / load: the charges of each catalyst (the game keeps them in its block entity).
NbtTag GameSession::catalystsToNbt() const {
    const auto num = [](int v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); };
    std::vector<NbtTag> list;
    for (const Catalyst& c : catalysts_) {
        std::vector<NbtTag> cursors;
        for (const SculkCursor& k : c.cursors) {
            NbtTag t = NbtTag::compound();
            t.put("x", num(k.pos[0])).put("y", num(k.pos[1])).put("z", num(k.pos[2])).put("charge", num(k.charge)).put("update_delay", num(k.updateDelay)).put("decay_delay", num(k.decayDelay));
            if (k.hasFacings) {
                int bits = 0;
                for (const int f : k.facings) bits |= 1 << f;
                t.put("facings", num(bits));
            }
            cursors.push_back(std::move(t));
        }
        NbtTag t = NbtTag::compound();
        t.put("x", num(c.pos[0])).put("y", num(c.pos[1])).put("z", num(c.pos[2])).put("bloom", num(c.bloom)).put("cursors", NbtTag::ofList(std::move(cursors)));
        list.push_back(std::move(t));
    }
    return NbtTag::ofList(std::move(list));
}

void GameSession::catalystsFromNbt(const NbtTag& mobs) {
    catalysts_.clear();
    const NbtTag* list = mobs.type == NbtTag::Type::Compound ? mobs.get("Catalysts") : nullptr;
    if (list == nullptr) return;
    const auto num = [](const NbtTag& t, const char* key) { return static_cast<int>(t.getInt(key)); };
    for (const NbtTag& t : list->items) {
        Catalyst c{{num(t, "x"), num(t, "y"), num(t, "z")}, num(t, "bloom"), {}};
        if (const NbtTag* cursors = t.get("cursors")) {
            for (const NbtTag& k : cursors->items) {
                SculkCursor& cursor = c.cursors.emplace_back();
                cursor.pos = {num(k, "x"), num(k, "y"), num(k, "z")};
                cursor.charge = num(k, "charge"), cursor.updateDelay = num(k, "update_delay"), cursor.decayDelay = num(k, "decay_delay");
                cursor.hasFacings = k.contains("facings");
                for (int f = 0; f < 6; ++f) {
                    if ((num(k, "facings") >> f & 1) != 0) cursor.facings.push_back(f);
                }
            }
        }
        catalysts_.push_back(std::move(c));
    }
}

// SculkSpreader.updateCursors for every catalyst that has charges: each moves over the sculk and turns what it can into more.
void GameSession::tickCatalysts() {
    if (catalysts_.empty() || !support_ || !blockTags_) return;
    const auto stateOf = [this](const char* name) { return registry_->find(name).value_or(Block::Air); };
    const auto indexOf = [this](const char* name) { return registry_->findBlock(name).value_or(-1); };
    SculkRules rules;
    rules.sculkBlock = indexOf("sculk"), rules.veinBlock = indexOf("sculk_vein"), rules.catalystBlock = indexOf("sculk_catalyst"), rules.movingPistonBlock = indexOf("moving_piston"), rules.waterBlock = indexOf("water");
    rules.sculk = stateOf("sculk"), rules.vein = stateOf("sculk_vein"), rules.sensor = stateOf("sculk_sensor"), rules.shrieker = stateOf("sculk_shrieker"), rules.waterSource = stateOf("water");
    struct World {
        GameSession& s;
        bool tagged(const char* tag, Block b) const { return s.blockTags_->contains(tag, s.registry_->state(b).block); }
        Block get(int x, int y, int z) const { return s.renderer_.level().block(x, y, z); }
        void set(int x, int y, int z, Block b) { s.setBlock(x, y, z, b); }
        bool fullFace(Block b, int d) const {
            static constexpr int kFaces[6] = {3, 2, 5, 4, 1, 0};  // (down, up, north, south, west, east as BlockSupport numbers them)
            return s.support_->sturdy(b, kFaces[d]);
        }
        bool replaceable(Block b) const { return tagged("sculk_replaceable", b); }
        bool spreadsInto(Block b) const { return tagged("sculk_replaceable", b); }
        bool inhibits(Block b) const { return tagged("sculk_growth_inhibitors", b); }
        bool fire(Block b) const { return tagged("fire", b); }
        void spread(const std::array<int, 3>& p) {
            const std::array<double, 3> at = {p[0] + 0.5, p[1] + 0.5, p[2] + 0.5};
            s.playWorldSound("block.sculk.spread", SoundSource::Blocks, 1.0f, 1.0f, &at);
        }
    } world{*this};
    struct Random {
        std::mt19937& rng;
        int nextInt(int n) { return static_cast<int>(rng() % static_cast<unsigned>(n)); }
    } random{rng_};
    renderer_.beginBatch();
    for (Catalyst& c : catalysts_) {
        if (c.bloom > 0 && --c.bloom == 0) {
            const Block b = renderer_.level().block(c.pos[0], c.pos[1], c.pos[2]);
            if (registry_->get(b, "bloom") == "true") setBlock(c.pos[0], c.pos[1], c.pos[2], registry_->with(b, "bloom", "false"));
        }
        if (!isBlockNamed(renderer_.level().block(c.pos[0], c.pos[1], c.pos[2]), "sculk_catalyst")) c.cursors.clear();  // (broken: its charges go with it)
        std::vector<SculkCursor> kept;
        for (SculkCursor& cursor : c.cursors) {
            if (std::max({std::abs(cursor.pos[0] - c.pos[0]), std::abs(cursor.pos[1] - c.pos[1]), std::abs(cursor.pos[2] - c.pos[2])}) > 1024) continue;
            if (!renderer_.level().isLoaded(cursor.pos[0], cursor.pos[2])) {
                kept.push_back(std::move(cursor));
                continue;
            }
            updateSculkCursor(cursor, world, random, *registry_, rules, c.pos, true);
            const double x = cursor.pos[0] + 0.5, y = cursor.pos[1] + 0.5, z = cursor.pos[2] + 0.5;
            if (cursor.charge <= 0) {
                for (int i = 0; i < 4; ++i) (void)particles_.generic("sculk_charge_pop", x + (randomFloat() - 0.5f), y + (randomFloat() - 0.5f), z + (randomFloat() - 0.5f), 0.0, 0.02, 0.0);
                continue;
            }
            (void)particles_.generic("sculk_charge", x, y + 0.55, z, 0.0, 0.0, 0.0);
            // Two that meet become one, as long as it is not above 1000.
            const auto same = std::find_if(kept.begin(), kept.end(), [&](const SculkCursor& k) { return k.pos == cursor.pos && k.charge + cursor.charge <= 1000; });
            if (same != kept.end()) same->charge += cursor.charge, same->updateDelay = std::min(same->updateDelay, cursor.updateDelay);
            else kept.push_back(std::move(cursor));
        }
        c.cursors = std::move(kept);
    }
    renderer_.endBatch();
    std::erase_if(catalysts_, [](const Catalyst& c) { return c.bloom == 0 && c.cursors.empty(); });
}

// SculkShriekerBlockEntity.tryShriek: it shrieks for 90 ticks; one that can summon (an ancient city's) also warns the player (at most
// every 10 seconds, and not with a warden within 24): when it goes quiet, darkness for 13 seconds, and from the fourth warning on a warden comes
// up within 5 blocks (answerShriek). WardenSpawnTracker: a warning level falls by one every 10 minutes without a shriek; saved with the world.
void GameSession::shriek(int x, int y, int z) {
    if (remote_ || !mobSim_) return;
    const Block b = renderer_.level().block(x, y, z);
    if (registry_->type(b).name != "sculk_shrieker" || registry_->get(b, "shrieking") == "true") return;
    const bool summons = registry_->get(b, "can_summon") == "true";
    const bool warns = summons && gameRuleOn("spawn_wardens") && difficulty_ != 0 && !dead_ && info_.gameType != 1 && info_.gameType != 3;
    if (warns) {  // WardenSpawnTracker.tryWarn: refused, it does not even shriek
        if (warningCooldown_ > 0) return;
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead() && std::string_view(m.species->id) == "warden" && std::abs(m.x - x - 0.5) < 24.0 && std::abs(m.y + m.height / 2.0 - y - 0.5) < 24.0 && std::abs(m.z - z - 0.5) < 24.0) return;
        }
        warningCooldown_ = 200;
        warningDecay_ = 0;
        warningLevel_ = std::min(4, warningLevel_ + 1);
    }
    setBlock(x, y, z, registry_->with(b, "shrieking", "true"));
    shriekTimers_.push_back({x, y, z, 90, warns ? warningLevel_ : 0});
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    playWorldSound("block.sculk_shrieker.shriek", SoundSource::Blocks, 2.0f, 0.6f + randomFloat() * 0.4f, &at);
    particles_.spawn("shriek", at[0], y + 0.5, at[2], 0.0, 0.0, 0.0);  // (LevelEvent 3007: ten rings, 5 ticks apart; the rest from tickSculk)
    if (info_.gameType != 1 && info_.gameType != 3) mobSim_->hearVibration(at[0], at[1], at[2], 35);  // (GameEvent.SHRIEK is in #warden_can_listen)
}

// SculkShriekerBlockEntity.tryRespond, once the shriek is over: a warden comes up at the fourth warning, else one is heard; and the dark closes in.
void GameSession::answerShriek(int x, int y, int z, int warning) {
    if (warning <= 0 || !mobSim_ || !gameRuleOn("spawn_wardens") || dead_ || difficulty_ == 0 || info_.gameType == 1 || info_.gameType == 3) return;
    const std::array<double, 3> at = {x + 0.5, y + 0.5, z + 0.5};
    const double dx = player_.x - at[0], dy = player_.y - at[1], dz = player_.z - at[2];
    if (dx * dx + dy * dy + dz * dz < 40.0 * 40.0) addEffect({"darkness", 0, 260, true});  // (Warden.applyDarknessAround)
    static const char* const kWarn[4] = {"entity.warden.nearby_close", "entity.warden.nearby_closer", "entity.warden.nearby_closest", "entity.warden.listening_angry"};
    for (int tries = 0; tries < 20 && warning >= 4; ++tries) {  // SpawnUtil.trySpawnMob: within 5 across and 6 up or down, on something solid, room for it
        const int sx = x + static_cast<int>(rng_() % 11u) - 5, sz = z + static_cast<int>(rng_() % 11u) - 5;
        for (int sy = y + 6; sy >= y - 6; --sy) {
            const auto free = [&](int yy) { return !registry_->state(renderer_.level().block(sx, yy, sz)).has(kStateFullCollision) && !registry_->state(renderer_.level().block(sx, yy, sz)).has(kStateLiquid); };
            if (registry_->state(renderer_.level().block(sx, sy - 1, sz)).has(kStateFullCollision) && free(sy) && free(sy + 1) && free(sy + 2)) {
                if (Mob* warden = mobSim_->spawn("warden", sx + 0.5, sy, sz + 0.5, true)) mobSim_->emerge(warden->id);  // (its emerge sound comes with it)
                return;
            }
        }
    }
    playWorldSound(kWarn[std::min(warning, 4) - 1], SoundSource::Hostile, 5.0f, 1.0f, &at);
}

// Each tick: the active ones go quiet (cooldown) after 30 ticks, the cooling ones listen again after 10; once a second the sensors round
// the player (16 blocks) are found again.
void GameSession::tickSculk() {
    if (remote_) return;
    if (!vibrations_.empty()) {  // (here and not where they are made: a shrieker may bring a warden up, and the mobs are not being gone through now)
        const std::vector<Vibration> made = std::exchange(vibrations_, {});  // (what these set off comes next tick)
        for (int f = 15; f > 0; --f) {  // (VibrationSelector: of one tick's, the highest frequency)
            for (const Vibration& v : made) {
                if (v.frequency == f) hearVibration(v);
            }
        }
    }
    tickCatalysts();
    if (warningCooldown_ > 0) --warningCooldown_;
    if (warningLevel_ > 0 && ++warningDecay_ >= 12000) {
        warningDecay_ = 0;
        --warningLevel_;
    }
    std::vector<SculkTimer> over;
    std::erase_if(shriekTimers_, [&](SculkTimer& t) {
        if (--t.ticks > 0) {
            if (const int gone = 90 - t.ticks; gone % 5 == 0 && gone < 50) particles_.spawn("shriek", t.x + 0.5, t.y + 0.5, t.z + 0.5, 0.0, 0.0, 0.0);
            return false;
        }
        const Block b = renderer_.level().block(t.x, t.y, t.z);
        if (registry_->type(b).name == "sculk_shrieker") setBlock(t.x, t.y, t.z, registry_->with(b, "shrieking", "false"));
        over.push_back(t);  // (SculkShriekerBlock.tick and affectNeighborsAfterRemoval: broken meanwhile, it answers too)
        return true;
    });
    for (const SculkTimer& t : over) answerShriek(t.x, t.y, t.z, t.warning);
    if (gameTime_ % 20 == 0) {
        sculkSensors_.clear();
        shriekers_.clear();
        const int px = static_cast<int>(std::floor(player_.x)), py = static_cast<int>(std::floor(player_.y)), pz = static_cast<int>(std::floor(player_.z));
        const auto index = [this](std::string_view name) { return registry_->findBlock(name).value_or(-1); };
        const int sensor = index("sculk_sensor"), calibrated = index("calibrated_sculk_sensor"), shrieker = index("sculk_shrieker");
        const auto kind = [&](Block b) { return static_cast<int>(registry_->state(b).block); };
        renderer_.level().find(px - 16, py - 16, pz - 16, px + 16, py + 16, pz + 16,
                               [&](Block b) {
                                   const int n = kind(b);
                                   return n == sensor || n == calibrated || n == shrieker;
                               },
                               [&](int x, int y, int z, Block b) {
                                   const int n = kind(b);
                                   (n == shrieker ? shriekers_ : sculkSensors_).push_back({x, y, z});
                               });
        sculkEars_ = !sculkSensors_.empty();
        for (std::size_t i = 0; mobSim_ && !sculkEars_ && i < mobSim_->mobs().size(); ++i) sculkEars_ = std::string_view(mobSim_->mobs()[i].species->id) == "warden";
        if (mobSim_) mobSim_->setListened(sculkEars_);
    }
    std::erase_if(sculkTimers_, [this](SculkTimer& t) {
        if (--t.ticks > 0) return false;
        const Block b = renderer_.level().block(t.x, t.y, t.z);
        const std::string& n = registry_->type(b).name;
        if (n != "sculk_sensor" && n != "calibrated_sculk_sensor") return true;
        if (registry_->get(b, "sculk_sensor_phase") == "active") {
            setBlock(t.x, t.y, t.z, registry_->with(registry_->with(b, "sculk_sensor_phase", "cooldown"), "power", "0"));
            const std::array<double, 3> at = {t.x + 0.5, t.y + 0.5, t.z + 0.5};
            playWorldSound("block.sculk_sensor.clicking_stop", SoundSource::Blocks, 1.0f, randomFloat() * 0.2f + 0.8f, &at);
            t.ticks = 10;
            return false;
        }
        setBlock(t.x, t.y, t.z, registry_->with(b, "sculk_sensor_phase", "inactive"));
        return true;
    });
}

// CreakingHeartBlock / CreakingHeartBlockEntity, once a second for the hearts round the player: uprooted unless a pale oak log of its axis
// is at each end; awake at night, else dormant; an awake natural one with a survival player within 32 and no creaking of its own makes
// one within 16 blocks, on something solid. ponytail: no resin, no particles.
void GameSession::tickCreakingHearts() {
    if (remote_ || !mobSim_ || gameTime_ % 20 != 5) return;
    const Level& level = renderer_.level();
    creakingHearts_.clear();
    if (dimension_ == 0) {  // (as far as a heart sees a player, and what a creaking can walk from it)
        const int px = static_cast<int>(std::floor(player_.x)), py = static_cast<int>(std::floor(player_.y)), pz = static_cast<int>(std::floor(player_.z));
        const int heart = registry_->findBlock("creaking_heart").value_or(-1);
        level.find(px - 34, py - 34, pz - 34, px + 34, py + 34, pz + 34, [&](Block b) { return static_cast<int>(registry_->state(b).block) == heart; },
                   [&](int x, int y, int z, Block) { creakingHearts_.push_back({x, y, z}); });
    }
    const float dark = (timeline_ ? timeline_->darkSteps(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_)).darkSteps);
    const bool night = dimension_ == 0 && dark >= 4.0f;
    for (const auto& h : creakingHearts_) {
        const Block b = level.block(h[0], h[1], h[2]);
        if (registry_->type(b).name != "creaking_heart") continue;
        const std::string axis(registry_->get(b, "axis"));
        const int ax = axis == "x" ? 1 : 0, ay = axis == "y" ? 1 : 0, az = axis == "z" ? 1 : 0;
        const auto log = [&](int x, int y, int z) {
            const Block l = level.block(x, y, z);
            return registry_->type(l).name == "pale_oak_log" && registry_->get(l, "axis") == axis;
        };
        const bool rooted = log(h[0] + ax, h[1] + ay, h[2] + az) && log(h[0] - ax, h[1] - ay, h[2] - az);
        const char* state = !rooted ? "uprooted" : night ? "awake" : "dormant";
        if (registry_->get(b, "creaking_heart_state") != state) setBlock(h[0], h[1], h[2], registry_->with(b, "creaking_heart_state", state));
        if (std::string_view(state) != "awake" || registry_->get(b, "natural") != "true" || dead_ || (info_.gameType != 0 && info_.gameType != 2)) continue;
        const double dx = player_.x - (h[0] + 0.5), dz = player_.z - (h[2] + 0.5);
        if (dx * dx + dz * dz > 32.0 * 32.0) continue;
        bool has = false;
        for (Mob& m : mobSim_->mobs()) {
            const bool own = !m.dead() && m.anchored && std::string_view(m.species->id) == "creaking" && static_cast<int>(m.anchorX) == h[0] && static_cast<int>(m.anchorY) == h[1] && static_cast<int>(m.anchorZ) == h[2];
            if (!own) continue;
            has = true;  // (one that got more than 34 blocks away goes, and the heart makes another)
            if (std::hypot(m.x - (h[0] + 0.5), m.y - (h[1] + 0.5), m.z - (h[2] + 0.5)) > 34.0) mobSim_->discard(m.id);
        }
        if (has) continue;
        for (int tries = 0; tries < 20; ++tries) {
            const int sx = h[0] + static_cast<int>(rng_() % 33u) - 16, sz = h[2] + static_cast<int>(rng_() % 33u) - 16;
            for (int sy = h[1] + 8; sy >= h[1] - 8; --sy) {
                if (!registry_->state(level.block(sx, sy - 1, sz)).has(kStateFullCollision) || !registry_->isAir(level.block(sx, sy, sz)) || !registry_->isAir(level.block(sx, sy + 1, sz)) ||
                    !registry_->isAir(level.block(sx, sy + 2, sz)))
                    continue;
                if (Mob* c = mobSim_->spawn("creaking", sx + 0.5, sy, sz + 0.5, true)) {
                    c->anchored = true;
                    c->anchorX = h[0];
                    c->anchorY = h[1];
                    c->anchorZ = h[2];
                    const std::array<double, 3> at = {sx + 0.5, static_cast<double>(sy), sz + 0.5};
                    playWorldSound("entity.creaking.spawn", SoundSource::Hostile, 1.0f, 1.0f, &at);
                }
                tries = 100;
                break;
            }
        }
    }
}

}  // namespace falcon
