// GameSession: the weather (ServerLevel.advanceWeatherCycle, tickPrecipitation, tickThunder): rain and thunder that come and go, snow and ice
// that form in the cold while it rains, lightning, and what the client shows of it (the darker sky, the streaks of rain and snow, the sound).
#include "falcon/game/game_session.hpp"
#include "falcon/world/hazards.hpp"
#include "game_session_internal.hpp"

#include "falcon/world/block_physics.hpp"
#include "falcon/worldgen/biome.hpp"
#include "falcon/worldgen/legacy_noise.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

// The y above the highest block that stops movement or holds a fluid (Heightmap MOTION_BLOCKING), kMinY for an unloaded or empty column.
int GameSession::precipitationHeight(int x, int z) const {
    const Chunk* chunk = renderer_.level().chunk({chunkOf(x), chunkOf(z)});
    if (chunk == nullptr) return kMinY;
    for (int s = kSectionCount - 1; s >= 0; --s) {
        if (!chunk->sections[static_cast<std::size_t>(s)]) continue;
        for (int y = kMinY + s * 16 + 15; y >= kMinY + s * 16; --y) {
            const Block b = chunk->at(x & 15, y, z & 15);
            if (registry_->isAir(b)) continue;
            const StateInfo& st = registry_->state(b);
            if (st.has(kStateLiquid) || st.has(kStateWater) || !collisionShapes().boxes(b).empty()) return y + 1;
        }
    }
    return kMinY;
}

// Biome.getPrecipitationAt: none where the biome has none, snow where it is cold enough at that height, else rain.
GameSession::Precipitation GameSession::precipitationAt(int x, int y, int z) const {
    if (skyDimension() != 0) return Precipitation::None;
    const worldgen::BiomeInfo* here = biomeAt(x, y, z);
    if (here == nullptr) return Precipitation::None;
    const worldgen::BiomeInfo& info = *here;
    if (!info.hasPrecipitation) return Precipitation::None;
    const worldgen::BiomeTemperatureNoise& noise = worldgen::BiomeTemperatureNoise::instance();
    const float base = info.temperatureModifier == worldgen::TemperatureModifier::Frozen ? noise.frozen(x, z, info.temperature) : info.temperature;
    const worldgen::OverworldGenerator* generator = activeGenerator();
    return noise.lapse(base, x, y, z, generator != nullptr ? generator->seaLevel() : 63) < 0.15f ? Precipitation::Snow : Precipitation::Rain;
}

// Level.isRainingAt: raining, open to the sky there, and the biome rains (not snows) there.
bool GameSession::isRainingAt(int x, int y, int z) const {
    if (weather_.rainLevel <= 0.2f || skyDimension() != 0) return false;
    if (y < precipitationHeight(x, z)) return false;
    return precipitationAt(x, y, z) == Precipitation::Rain;
}

void GameSession::tickWeather() {
    // ClientLevel.tick: the End's flash on the day clock, and its sound (heard everywhere alike) 30 ticks after it starts.
    if (skyDimension() == 2) {
        endFlash_.tick(dayTime_);
        if (endFlash_.startedThisTick()) endFlashSoundIn_ = 30;
    }
    if (endFlashSoundIn_ > 0 && --endFlashSoundIn_ == 0 && skyDimension() == 2) {  // DirectionalSoundInstance: no fainter with the distance, but from its side
        const double turn = static_cast<double>(endFlash_.yAngle) * 3.14159265358979 / 180.0, flat = std::cos(static_cast<double>(endFlash_.xAngle) * 3.14159265358979 / 180.0) * 10.0;
        services_.sounds.setPan(services_.sounds.play("weather.end_flash", SoundSource::Weather, 1.0f, 1.0f), panTo(player_.x - std::sin(turn) * flat, player_.z + std::cos(turn) * flat));
    }
    if (skyFlash_ > 0) --skyFlash_;
    for (Bolt& b : bolts_) --b.life;
    std::erase_if(bolts_, [](const Bolt& b) { return b.life < 0; });
    if (remote_) return;  // (the rain and thunder levels come from the server, a step a tick)
    weather_.tick(  // (the Overworld's cycle runs on while the player is elsewhere; only it shows)
        gameRuleOn("advance_weather"), rng_);
    if (dimension_ != 0 || !ready_) return;

    // ServerLevel.tickChunk for the chunks near the player: thunder, and the ice and snow of the cold.
    const int pcx = chunkOf(static_cast<int>(std::floor(player_.x))), pcz = chunkOf(static_cast<int>(std::floor(player_.z)));
    const bool raining = weather_.rainLevel > 0.2f;
    const bool thundering = raining && weather_.thunder(1.0) > 0.9f;
    for (int cz = pcz - 8; cz <= pcz + 8; ++cz) {
        for (int cx = pcx - 8; cx <= pcx + 8; ++cx) {
            if (renderer_.level().chunk({cx, cz}) == nullptr) continue;
            if (thundering && std::uniform_int_distribution<int>(0, 99999)(rng_) == 0) {
                const auto at = lightningTarget(cx * 16 + static_cast<int>(rng_() % 16u), cz * 16 + static_cast<int>(rng_() % 16u));
                if (isRainingAt(at[0], at[1], at[2])) {
                    // ServerLevel.tickThunder: now and then the bolt leaves a skeleton horse, a trap, and harms nothing
                    const bool rod = registry_->type(renderer_.level().block(at[0], at[1] - 1, at[2])).name.ends_with("lightning_rod");
                    bool trap = mobSim_ && !rod && gameRuleOn("spawn_mobs") && randomFloat() < mobSim_->effectiveDifficulty(at[0], at[2]) * 0.01f;
                    if (trap) {
                        Mob* horse = mobSim_->spawn("skeleton_horse", at[0] + 0.5, at[1], at[2] + 0.5, false);
                        trap = horse != nullptr;
                        if (trap) horse->trap = true;
                    }
                    strikeLightning(at[0], at[1], at[2], trap);
                }
            }
            if (std::uniform_int_distribution<int>(0, 15)(rng_) != 0) continue;  // (tickPrecipitation: one column in 16 chunks a tick)
            const int x = cx * 16 + static_cast<int>(rng_() % 16u), z = cz * 16 + static_cast<int>(rng_() % 16u);
            const int top = precipitationHeight(x, z);
            if (top <= kMinY || top >= kMaxY) continue;
            const auto blockLight = [&](int px, int py, int pz) {
                int sky = 0, bl = 0;
                renderer_.lightAt(px, py, pz, sky, bl);
                return bl;
            };
            // Biome.shouldFreeze: still water at the top in the cold, in little block light, with something solid round it, becomes ice.
            const Block below = renderer_.level().block(x, top - 1, z);
            if (precipitationAt(x, top - 1, z) == Precipitation::Snow && registry_->type(below).name == "water" && registry_->state(below).fluidLevel == 0 && blockLight(x, top - 1, z) < 10) {
                bool edge = false;
                for (const auto& [dx, dz] : {std::pair{1, 0}, {-1, 0}, {0, 1}, {0, -1}}) edge = edge || registry_->type(renderer_.level().block(x + dx, top - 1, z + dz)).name != "water";
                if (edge) {
                    if (const auto ice = registry_->find("ice")) setBlock(x, top - 1, z, *ice);
                }
            }
            // CauldronBlock / LayeredCauldronBlock.handlePrecipitation: rain fills one under the sky (one time in twenty), snow (one in ten).
            if (raining) {
                const std::string& pot = registry_->type(below).name;
                const Precipitation kind = precipitationAt(x, top - 1, z);
                const char* full = kind == Precipitation::Rain ? "water_cauldron" : "powder_snow_cauldron";
                if (kind != Precipitation::None && (pot == "cauldron" || pot == full) && randomFloat() < (kind == Precipitation::Rain ? 0.05f : 0.1f)) {
                    const int level = pot == "cauldron" ? 0 : std::atoi(std::string(registry_->get(below, "level")).c_str());
                    const auto filled = registry_->find(full);
                    if (filled && level < 3) setBlock(x, top - 1, z, registry_->with(*filled, "level", std::to_string(level + 1)));
                }
            }
            // Biome.shouldSnow: while it rains, a snow layer on the ground in the cold where it can stand (the game rule snow_accumulation_height is 1).
            // More layers pile up to max_snow_accumulation_height (0: none at all).
            const int layers = std::atoi(gameRuleValue("max_snow_accumulation_height").c_str());
            const int lying = registry_->type(below).name == "snow" ? top - 1 : registry_->type(renderer_.level().block(x, top, z)).name == "snow" ? top : kMinY - 1;
            if (raining && layers > 1 && lying >= kMinY && precipitationAt(x, lying, z) == Precipitation::Snow && blockLight(x, lying, z) < 10) {
                const Block pile = renderer_.level().block(x, lying, z);
                const int now = std::atoi(std::string(registry_->get(pile, "layers")).c_str());
                if (now < std::min(layers, 8)) setBlock(x, lying, z, registry_->with(pile, "layers", std::to_string(now + 1)));
            } else if (raining && layers > 0 && precipitationAt(x, top, z) == Precipitation::Snow && registry_->isAir(renderer_.level().block(x, top, z)) && blockLight(x, top, z) < 10) {
                const auto snow = registry_->find("snow");
                const std::string& ground = registry_->type(below).name;
                const bool stands = ground != "ice" && ground != "packed_ice" && ground != "barrier" && ground != "honey_block" && ground != "soul_sand" &&
                                    (registry_->state(below).has(kStateFullCollision) || ground.find("leaves") != std::string::npos);
                if (snow && stands) setBlock(x, top, z, *snow);
            }
        }
    }
}

// ServerLevel.findLightningTargetAround: a lightning rod within 128 blocks that nothing covers draws the bolt; else what lives in the
// column's reach under the open sky; else the ground.
std::array<int, 3> GameSession::lightningTarget(int x, int z) {
    const int y = precipitationHeight(x, z);
    std::optional<std::array<int, 3>> rod;
    double nearest = 128.0 * 128.0;
    const auto isRod = [this](Block b) { return registry_->type(b).name.ends_with("lightning_rod"); };
    const auto rodAt = [&](int ex, int ey, int ez, Block b) {
        const double d = static_cast<double>(ex - x) * (ex - x) + static_cast<double>(ey - y) * (ey - y) + static_cast<double>(ez - z) * (ez - z);
        if (d >= nearest || !isRod(b) || precipitationHeight(ex, ez) != ey + 1) return;
        nearest = d;
        rod = {ex, ey + 1, ez};
    };
    for (int cz = chunkOf(z - 128); cz <= chunkOf(z + 128); ++cz) {  // (a structure's too: every loaded chunk in reach, for each bolt)
        for (int cx = chunkOf(x - 128); cx <= chunkOf(x + 128); ++cx) eachBlockIn(cx, cz, isRod, rodAt);
    }
    if (rod) return *rod;
    std::vector<std::array<int, 3>> living;
    const auto consider = [&](double px, double py, double pz) {
        const int bx = static_cast<int>(std::floor(px)), by = static_cast<int>(std::floor(py)), bz = static_cast<int>(std::floor(pz));
        if (std::abs(px - x) <= 3.0 && std::abs(pz - z) <= 3.0 && py >= y - 3.0 && by >= precipitationHeight(bx, bz)) living.push_back({bx, by, bz});
    };
    if (!dead_ && info_.gameType != 3) consider(player_.x, player_.y, player_.z);
    if (mobSim_) {
        for (const Mob& m : mobSim_->mobs()) {
            if (!m.dead()) consider(m.x, m.y, m.z);
        }
    }
    return living.empty() ? std::array{x, y, z} : living[rng_() % living.size()];
}

// LightningBolt.clearCopperOnLightningStrike: copper that is struck (or that the struck rod stands on) is as new, and three to five walks
// of up to eight steps from it each take a stage off the copper they come over.
void GameSession::cleanCopper(int x, int y, int z) {
    const Level& level = renderer_.level();
    std::array<int, 3> at = {x, y, z};
    if (const Block rod = level.block(x, y, z); registry_->type(rod).name.ends_with("lightning_rod")) {
        const std::string_view facing = registry_->get(rod, "facing");
        if (facing == "up") --at[1];
        else if (facing == "down") ++at[1];
        else if (facing == "north") ++at[2];
        else if (facing == "south") --at[2];
        else if (facing == "west") ++at[0];
        else if (facing == "east") --at[0];
    }
    const auto scrape = [&](const std::array<int, 3>& p, bool all) {
        Block b = level.block(p[0], p[1], p[2]);
        bool any = false;
        for (std::string next = scrapedCopper(registry_->type(b).name); !next.empty(); next = all ? scrapedCopper(registry_->type(b).name) : std::string()) {
            const auto clean = withSameProperties(b, next);
            if (!clean) break;
            b = *clean;
            any = true;
        }
        if (any) setBlock(p[0], p[1], p[2], b);
        return any;
    };
    const std::string& struck = registry_->type(level.block(at[0], at[1], at[2])).name;
    if (struck.find("copper") == std::string::npos || struck.starts_with("waxed_")) return;
    (void)scrape(at, true);
    const auto step = [this] { return static_cast<int>(rng_() % 3u) - 1; };
    for (int walks = 3 + static_cast<int>(rng_() % 3u); walks > 0; --walks) {
        std::array<int, 3> p = at;
        for (int steps = 1 + static_cast<int>(rng_() % 8u); steps > 0; --steps) {
            bool found = false;
            for (int tries = 0; tries < 10 && !found; ++tries) {
                const std::array<int, 3> next = {p[0] + step(), p[1] + step(), p[2] + step()};
                if (!scrape(next, false)) continue;
                p = next;
                found = true;
            }
            if (!found) break;
        }
    }
}

// LightningBolt: a flash of the sky, thunder heard everywhere, fire where it strikes, and five points of damage (and burning) to the player near it.
std::vector<std::string> GameSession::strikeLightning(int x, int y, int z, bool harmless) {
    bolts_.push_back({x + 0.5, static_cast<double>(y), z + 0.5, 2, static_cast<std::uint64_t>(rng_())});
    skyFlash_ = 2;
    const std::array<double, 3> at = {x + 0.5, static_cast<double>(y), z + 0.5};
    playWorldSound("entity.lightning_bolt.thunder", SoundSource::Weather, 10000.0f, 0.8f + randomFloat() * 0.2f, &at);
    playWorldSound("entity.lightning_bolt.impact", SoundSource::Weather, 2.0f, 0.5f + randomFloat() * 0.2f, &at);
    if (harmless) return {};
    if (redstone_) redstone_->pulseRod(x, y - 1, z);
    cleanCopper(x, y - 1, z);
    const bool lit = physics_ && physics_->canPlaceFireAt(x, y, z);
    if (lit) setBlock(x, y, z, physics_->fireStateAt(x, y, z));
    if (mobSim_ && advancementWaits("lightning_strike")) {  // (LightningBolt.tick: who stands within 15 and is not struck)
        AdvancementContext c;
        for (const Mob& m : mobSim_->mobs()) {
            const double mx = std::abs(m.x - at[0]), mz = std::abs(m.z - at[2]);
            if (!m.dead() && mx <= 15.0 && mz <= 15.0 && std::abs(m.y - at[1]) <= 15.0 && (mx > 3.3 || mz > 3.3 || m.y + m.height < y - 3.0 || m.y > y + 9.0)) c.is("bystander.entity_type", m.species->id);
        }
        c.number("lightning.distance.absolute", std::hypot(std::hypot(player_.x - at[0], player_.z - at[2]), player_.y - at[1])).number("lightning.blocks_set_on_fire", lit ? 1.0 : 0.0);
        advancementEvent("lightning_strike", std::move(c));
    }
    std::vector<std::string> struck;
    if (mobSim_) struck = mobSim_->thunderHit(at[0], at[1], at[2], difficulty_);
    const double dx = player_.x - at[0], dz = player_.z - at[2];
    if (!dead_ && survivalBars() && std::abs(dx) <= 3.3 && std::abs(dz) <= 3.3 && player_.y >= y - 3.0 && player_.y <= y + 9.0) {
        hurt(5.0f, false, false, DamageKind::Generic, "lightningBolt");
        burnTicks_ = std::max(burnTicks_, 160);
    }
    return struck;
}

// What the frame draws of it: the columns round the camera where rain or snow falls (WeatherEffectRenderer), worked out once a tick, and a
// rain sound now and then from where a drop lands.
void GameSession::tickWeatherEffects() {
    weatherColumns_.clear();
    if (skyDimension() != 0 || weather_.rainLevel <= 0.0f) return;
    const int radius = std::clamp(services_.options.weatherRadius, 3, 10);
    const int px = static_cast<int>(std::floor(player_.x)), pz = static_cast<int>(std::floor(player_.z));
    const int py = static_cast<int>(std::floor(player_.eyeY()));
    std::array<double, 3> soundAt{};
    int soundCount = 0;
    for (int z = pz - radius; z <= pz + radius; ++z) {
        for (int x = px - radius; x <= px + radius; ++x) {
            if ((x - px) * (x - px) + (z - pz) * (z - pz) > radius * radius) continue;
            const int height = precipitationHeight(x, z);
            const int lower = std::max(py - radius, height), upper = std::max(py + radius, height);
            if (lower == upper) continue;
            const Precipitation kind = precipitationAt(x, std::max(py, height), z);
            if (kind == Precipitation::None) continue;
            int sky = 15, block = 0;
            renderer_.lightAt(x, std::max(py, height), z, sky, block);
            weatherColumns_.push_back({x, z, lower, upper, kind == Precipitation::Snow, static_cast<std::uint8_t>(sky), static_cast<std::uint8_t>(block)});
            if (kind == Precipitation::Rain && height <= py + radius && std::uniform_int_distribution<int>(0, ++soundCount)(rng_) == 0) soundAt = {x + 0.5, static_cast<double>(height), z + 0.5};
        }
    }
    // WeatherEffectRenderer.tickRainParticles: a sound every few ticks, from above the player sounding quieter.
    if (soundCount > 0 && std::uniform_int_distribution<int>(0, 2)(rng_) < rainSoundTime_++) {
        rainSoundTime_ = 0;
        const bool above = soundAt[1] > player_.y + 1.0 && precipitationHeight(px, pz) > static_cast<int>(std::floor(player_.y));
        playWorldSound(above ? "weather.rain.above" : "weather.rain", SoundSource::Weather, above ? 0.1f : 0.2f, above ? 0.5f : 1.0f, &soundAt);
    }
}

// The sky in the rain (ClientLevel.getSkyColor, FogRenderer, getSkyDarken): greyer and darker, the stars hidden, a flash of lightning.
void GameSession::applyWeatherToSky(daycycle::Sky& sky) const {
    if (skyDimension() != 0) return;
    const float rain = weather_.rain(partialTick_), thunder = weather_.thunder(partialTick_);
    if (rain <= 0.0f && skyFlash_ <= 0) return;
    const auto grey = [](std::array<float, 3>& c, float level, float keep, float lumScale) {
        if (level <= 0.0f) return;
        const float lum = (c[0] * 0.3f + c[1] * 0.59f + c[2] * 0.11f) * lumScale;
        const float j = 1.0f - level * keep;
        for (float& v : c) v = v * j + lum * (1.0f - j);
    };
    grey(sky.zenith, rain, 0.75f, 0.6f);
    grey(sky.zenith, thunder, 0.75f, 0.2f);
    std::array<float, 3> cloud = {sky.cloud[0], sky.cloud[1], sky.cloud[2]};  // (the clouds grey further: the game's getCloudColor)
    grey(cloud, rain, 0.95f, 0.6f);
    grey(cloud, thunder, 0.95f, 0.2f);
    for (std::size_t c = 0; c < 3; ++c) sky.cloud[c] = cloud[c];
    for (int i = 0; i < 2; ++i) sky.horizon[static_cast<std::size_t>(i)] *= 1.0f - rain * 0.5f;  // (the fog: FogRenderer)
    sky.horizon[2] *= 1.0f - rain * 0.4f;
    for (float& v : sky.horizon) v *= 1.0f - thunder * 0.5f;
    sky.stars *= 1.0f - rain;
    const float dim = (1.0f - rain * 5.0f / 16.0f) * (1.0f - thunder * 5.0f / 16.0f);
    sky.skyLightFactor = 0.2f + (sky.skyLightFactor - 0.2f) * dim;
    sky.darkSteps = 11.0f - (11.0f - sky.darkSteps) * dim;
    if (skyFlash_ > 0) {  // (the lightning's flash lights the sky for its two ticks)
        sky.skyLightFactor = 1.0f;
        for (float& v : sky.zenith) v = std::min(1.0f, v + 0.6f);
    }
}

// The world border each tick: it moves if it is growing or shrinking; a player who was inside cannot step out (the game collides with it); one
// left outside (it shrank past them) is hurt by the blocks they are past the safe zone (LivingEntity.baseTick).
void GameSession::tickBorder() {
    border_.tick();
    if (dead_) return;
    const double half = 0.3;  // (half the player's width)
    if (insideBorder_ && !border_.inside(player_.x, player_.z) && info_.gameType != 3) {
        const double x = std::clamp(player_.x, border_.minX() + half, border_.maxX() - half);
        const double z = std::clamp(player_.z, border_.minZ() + half, border_.maxZ() - half);
        player_.setPosition(x, player_.y, z);
        player_.vx = player_.vz = 0.0;
    }
    insideBorder_ = border_.inside(player_.x, player_.z);
    const double past = border_.distanceInside(player_.x, player_.z) + border_.safeZone;
    if (past < 0.0 && border_.damagePerBlock > 0.0 && survivalBars() && !remote_) hurt(static_cast<float>(std::max(1.0, std::floor(-past * border_.damagePerBlock))));
}

}  // namespace falcon
