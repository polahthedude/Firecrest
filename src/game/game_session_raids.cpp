// GameSession: pillager patrols (PatrolSpawner), bad omen, and raids (Raid, Raids).
#include "falcon/game/game_session.hpp"
#include "game_session_internal.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {

namespace {
// Raid.RaiderType: how many of each come in waves 1 to 7 (index 0 unused).
struct RaiderWave {
    const char* id;
    int count[8];
};
constexpr RaiderWave kRaiders[] = {
    {"vindicator", {0, 0, 2, 0, 1, 4, 2, 5}}, {"evoker", {0, 0, 0, 0, 0, 1, 1, 2}}, {"pillager", {0, 4, 3, 3, 4, 4, 4, 2}},
    {"witch", {0, 0, 0, 0, 3, 0, 0, 1}},      {"ravager", {0, 0, 0, 1, 0, 1, 0, 2}},
};

// Raid.getPotentialBonusSpawns: how many more of a kind may come, by the difficulty (1 easy .. 3 hard); 0 to that many do.
int raidBonus(std::string_view id, int difficulty, int wave, bool bonusWave, std::mt19937& random) {
    int most = 0;
    if (id == "vindicator" || id == "pillager") most = difficulty <= 1 ? static_cast<int>(random() % 2u) : difficulty == 2 ? 1 : 2;
    else if (id == "witch") most = difficulty > 1 && wave > 2 && wave != 4 ? 1 : 0;
    else if (id == "ravager") most = difficulty > 1 && bonusWave ? 1 : 0;
    return most > 0 ? static_cast<int>(random() % static_cast<unsigned>(most + 1)) : 0;
}

bool villagerNear(const Mobs& mobs, double x, double z, double r) {
    for (const Mob& m : mobs.mobs()) {
        if (!m.dead() && std::string_view(m.species->id) == "villager" && std::abs(m.x - x) < r && std::abs(m.z - z) < r) return true;
    }
    return false;
}
}  // namespace

// A free place on the ground near (x, z) (the surface, two blocks of room), or false.
bool GameSession::groundNear(int x, int z, int spread, std::array<int, 3>& out) {
    const Level& level = renderer_.level();
    for (int tries = 0; tries < 10; ++tries) {
        const int sx = x + static_cast<int>(rng_() % static_cast<unsigned>(2 * spread + 1)) - spread, sz = z + static_cast<int>(rng_() % static_cast<unsigned>(2 * spread + 1)) - spread;
        if (!level.isLoaded(sx, sz)) continue;
        const int y = renderer_.surfaceHeight(sx, sz) + 1;
        const std::string& ground = registry_->type(level.block(sx, y - 1, sz)).name;
        if (ground == "water" || ground == "lava" || !registry_->isAir(level.block(sx, y, sz)) || !registry_->isAir(level.block(sx, y + 1, sz))) continue;
        out = {sx, y, sz};
        return true;
    }
    return false;
}

// PatrolSpawner: every 10 to 11 minutes, from the fifth day, by day, one time in five, away from villages: a patrol of pillagers 24 to 48
// blocks off (as many as the local difficulty rounded up, plus one), the first its captain. Not in mushroom
// fields. They set out together for a place up to 500 blocks off (MobBrain::patrolMove).
void GameSession::tickPatrols() {
    if (dimension_ != 0 || --patrolTimer_ > 0) return;
    patrolTimer_ = 12000 + static_cast<int>(rng_() % 1200u);
    if (!gameRuleOn("spawn_patrols") || !gameRuleOn("spawn_monsters") || difficulty_ == 0 || dead_ || info_.gameType == 3) return;
    const float dark = (timeline_ ? timeline_->darkSteps(static_cast<double>(dayTime_)) : daycycle::sky(static_cast<double>(dayTime_)).darkSteps);
    if (dayTime_ / 24000 < 5 || dark >= 4.0f || rng_() % 5u != 0) return;
    if (villagerNear(*mobSim_, player_.x, player_.z, 64.0)) return;
    const int sign1 = rng_() % 2u == 0 ? -1 : 1, sign2 = rng_() % 2u == 0 ? -1 : 1;
    const int x = static_cast<int>(std::floor(player_.x)) + sign1 * (24 + static_cast<int>(rng_() % 24u));
    const int z = static_cast<int>(std::floor(player_.z)) + sign2 * (24 + static_cast<int>(rng_() % 24u));
    const int n = static_cast<int>(std::ceil(mobSim_->effectiveDifficulty(x, z))) + 1;
    const std::array<int, 2> to = {x - 500 + static_cast<int>(rng_() % 1000u), z - 500 + static_cast<int>(rng_() % 1000u)};
    for (int i = 0; i < n; ++i) {
        std::array<int, 3> at;
        if (!groundNear(x, z, 4, at)) continue;
        if (biomeNameAt(at[0], at[1], at[2]) == "minecraft:mushroom_fields") return;  // (gameplay/can_pillager_patrol_spawn)
        if (Mob* p = mobSim_->spawn("pillager", at[0] + 0.5, at[1], at[2] + 0.5, true)) {
            if (i == 0) makeCaptain(*p);
            p->patrolTo = to;
        }
    }
}

void GameSession::tickInhabited() {
    if (gameTime_ % 20 != 0 || info_.gameType == 3) return;
    const auto square = [](double v) { return static_cast<int>(std::floor(v / 64.0)); };
    for (int x = square(player_.x - 128.0); x <= square(player_.x + 128.0); ++x) {
        for (int z = square(player_.z - 128.0); z <= square(player_.z + 128.0); ++z) {
            if (std::hypot(x * 64.0 + 32.0 - player_.x, z * 64.0 + 32.0 - player_.z) < 128.0) inhabited_[{dimension_, x, z}] += 20;
        }
    }
    if (inhabited_.size() > 2048) std::erase_if(inhabited_, [](const auto& square) { return square.second < 6000; });
}

// ServerLevel.isVillage: within a chunk section of a bed, a work site or a bell that a villager has.
static bool inVillage(const Mobs& mobs, double x, double y, double z) {
    const auto section = [](double v) { return static_cast<int>(std::floor(v / 16.0)); };
    const auto near = [&](const std::optional<std::array<int, 3>>& at) {
        return at && std::abs(section((*at)[0]) - section(x)) <= 1 && std::abs(section((*at)[1]) - section(y)) <= 1 && std::abs(section((*at)[2]) - section(z)) <= 1;
    };
    return std::any_of(mobs.mobs().begin(), mobs.mobs().end(), [&](const Mob& m) {
        return !m.dead() && std::string_view(m.species->id) == "villager" && (near(m.home) || near(m.jobSite) || near(m.meetingPoint));
    });
}

// VillageSiege: at midnight, one night in ten, twenty zombies gather 32 blocks from a player who is in a village and come one every other
// tick, where the village and no block's light is. (The game does not save it either: leaving the world ends it.)
void GameSession::tickSiege() {
    if (dimension_ != 0 || dead_ || difficulty_ == 0) return;
    const auto place = [this](std::array<int, 3>& at) {
        for (int tries = 0; tries < 10; ++tries) {
            int sky = 0, block = 0;
            if (!groundNear(siege_.x, siege_.z, 8, at) || !inVillage(*mobSim_, at[0], at[1], at[2])) continue;
            renderer_.lightAt(at[0], at[1], at[2], sky, block);
            if (block == 0) return true;
        }
        return false;
    };
    std::array<int, 3> at{};
    if (dayTime_ % 24000 == 18000 && siege_.left == 0 && rng_() % 10u == 0 && gameRuleOn("spawn_mobs") && gameRuleOn("spawn_monsters") && info_.gameType != 3 &&
        inVillage(*mobSim_, player_.x, player_.y, player_.z) &&
        !biomeInTag(std::string(biomeNameAt(static_cast<int>(std::floor(player_.x)), static_cast<int>(std::floor(player_.y)), static_cast<int>(std::floor(player_.z)))), "without_zombie_sieges")) {
        for (int tries = 0; tries < 10 && siege_.left == 0; ++tries) {
            const double a = static_cast<double>(randomFloat()) * 6.28318530718;
            siege_.x = static_cast<int>(std::floor(player_.x + std::cos(a) * 32.0)), siege_.z = static_cast<int>(std::floor(player_.z + std::sin(a) * 32.0));
            if (place(at)) siege_.left = 20;
        }
    }
    if (siege_.left == 0 || gameTime_ % 2 != 0) return;
    --siege_.left;
    if (place(at)) (void)mobSim_->spawn("zombie", at[0] + 0.5, at[1], at[2] + 0.5, false);
}

// Bad omen in a village (a villager within 32 blocks) turns into raid omen; when that runs out the raid begins there. Raid: as many waves
// as the difficulty says (3, 5, 7, and one more for an omen above I), each the game's mix for that wave, coming 32 blocks out with the
// horn; 15 seconds between waves; the red bar shows what is left; when the last wave is gone the player is a hero of the village. It is
// lost when no villager is left near (the raiders then cheer for 30 seconds), and stops when the player goes more than 128 blocks off.
// The raid is saved (raidToNbt) and its raiders found again by their inRaid. They go for a player they see, else the villagers, else to the
// raid's middle and from bed to bed (MobBrain::raidMove).
void GameSession::tickRaid() {
    if (remote_ || !mobSim_ || dimension_ != 0) return;
    if (!raid_.active) {
        if (effects_.level("bad_omen") >= 0 && !dead_ && info_.gameType != 3 && villagerNear(*mobSim_, player_.x, player_.z, 32.0) && gameRuleOn("raids")) {
            const int level = effects_.level("bad_omen");
            (void)effects_.remove("bad_omen");
            addEffect({"raid_omen", level, 600, true});
        }
        const StatusEffect* omen = effects_.find("raid_omen");
        if (omen != nullptr && omen->duration <= 20) {
            raid_ = Raid{};
            raid_.active = true;
            addStat("custom/raid_trigger");
            raid_.center = {player_.x, player_.y, player_.z};
            raid_.omen = omen->amplifier + 1;
            raid_.waves = (difficulty_ <= 1 ? 3 : difficulty_ == 2 ? 5 : 7) + (raid_.omen > 1 ? 1 : 0);
            raid_.cooldown = 300;
        }
        return;
    }
    const double dx = player_.x - raid_.center[0], dz = player_.z - raid_.center[2];
    std::erase_if(raid_.raiders, [&](int id) {
        const Mob* m = mobSim_->find(id);
        return m == nullptr || m->dead();
    });
    for (const Mob& m : mobSim_->mobs()) {  // (after a reload the raiders have new ids: they are known by inRaid)
        if (m.inRaid && !m.dead() && std::find(raid_.raiders.begin(), raid_.raiders.end(), m.id) == raid_.raiders.end()) raid_.raiders.push_back(m.id);
    }
    if (raid_.celebrate > 0) {  // (lost: the raiders cheer, then it is over)
        if (--raid_.celebrate == 0) raid_.active = false;
        return;
    }
    if (dx * dx + dz * dz > 128.0 * 128.0) {
        raid_.active = false;  // (stopped)
        return;
    }
    if (!villagerNear(*mobSim_, raid_.center[0], raid_.center[2], 64.0) && raid_.wave > 0) {  // lost
        raid_.celebrate = 600;
        for (const int id : raid_.raiders) {
            if (Mob* m = mobSim_->find(id)) m->celebrating = 600;
        }
        playWorldSound("event.raid.horn", SoundSource::Hostile, 0.6f, 0.6f);
        return;
    }
    if (!raid_.raiders.empty()) return;
    if (raid_.wave >= raid_.waves) {  // won
        raid_.active = false;
        addStat("custom/raid_win");
        advancementEvent("hero_of_the_village");
        addEffect({"hero_of_the_village", std::max(0, raid_.omen - 1), 48000, true});
        playWorldSound("ui.toast.challenge_complete", SoundSource::Master, 1.0f, 1.0f);
        return;
    }
    if (--raid_.cooldown > 0) return;
    ++raid_.wave;
    raid_.cooldown = 300;
    // (Raid.spawnGroup: the omen's extra wave is the last one's again; from wave 5 ravagers carry a pillager, from 7 an evoker, the next vindicators)
    const int groups = difficulty_ <= 1 ? 3 : difficulty_ == 2 ? 5 : 7, index = std::min(raid_.wave, groups);
    const bool bonusWave = raid_.wave > groups;
    const double a = static_cast<double>(randomFloat()) * 6.2831853;
    const int sx = static_cast<int>(std::floor(raid_.center[0] + std::cos(a) * 32.0)), sz = static_cast<int>(std::floor(raid_.center[2] + std::sin(a) * 32.0));
    raid_.total = 0.0f;
    bool leader = true;
    const auto joins = [this](Mob& m) {
        m.inRaid = true;
        raid_.raiders.push_back(m.id);
        raid_.total += m.health;
    };
    for (const RaiderWave& r : kRaiders) {
        const int count = r.count[index] + raidBonus(r.id, difficulty_, raid_.wave, bonusWave, rng_);
        for (int i = 0; i < count; ++i) {
            std::array<int, 3> at;
            if (!groundNear(sx, sz, 5, at)) continue;
            if (Mob* m = mobSim_->spawn(r.id, at[0] + 0.5, at[1], at[2] + 0.5, true)) {
                if (leader && std::string_view(r.id) != "ravager" && std::string_view(r.id) != "witch") makeCaptain(*m), leader = false;
                joins(*m);
                const char* rider = std::string_view(r.id) != "ravager" ? nullptr : raid_.wave == 5 ? "pillager" : raid_.wave >= 7 ? (i == 0 ? "evoker" : "vindicator") : nullptr;
                if (rider == nullptr) continue;
                const int mount = m->id;
                if (Mob* up = mobSim_->spawn(rider, at[0] + 0.5, at[1], at[2] + 0.5, true)) {
                    joins(*up);
                    if (Mob* under = mobSim_->find(mount)) (void)seatRider(*under, *up);  // (the list may have moved)
                }
            }
        }
    }
    const std::array<double, 3> at = {static_cast<double>(sx), raid_.center[1], static_cast<double>(sz)};
    playWorldSound("event.raid.horn", SoundSource::Hostile, 64.0f, 1.0f, &at);
}

NbtTag GameSession::raidToNbt() const {
    if (!raid_.active) return NbtTag{};
    const auto i = [](long long v) { return NbtTag::ofInteger(NbtTag::Type::Int, v); };
    NbtTag t = NbtTag::compound();
    t.put("x", i(std::llround(raid_.center[0]))).put("y", i(std::llround(raid_.center[1]))).put("z", i(std::llround(raid_.center[2])));
    t.put("omen", i(raid_.omen)).put("wave", i(raid_.wave)).put("waves", i(raid_.waves)).put("cooldown", i(raid_.cooldown)).put("celebrate", i(raid_.celebrate));
    t.put("total", i(std::llround(raid_.total)));
    return t;
}

void GameSession::raidFromNbt(const NbtTag& t) {
    raid_ = Raid{};
    if (t.type != NbtTag::Type::Compound) return;
    raid_.active = true;
    raid_.center = {static_cast<double>(t.getInt("x")), static_cast<double>(t.getInt("y")), static_cast<double>(t.getInt("z"))};
    raid_.omen = static_cast<int>(t.getInt("omen", 1));
    raid_.wave = static_cast<int>(t.getInt("wave"));
    raid_.waves = static_cast<int>(t.getInt("waves"));
    raid_.cooldown = static_cast<int>(t.getInt("cooldown"));
    raid_.celebrate = static_cast<int>(t.getInt("celebrate"));
    raid_.total = static_cast<float>(t.getInt("total"));
}

// The raid's bar (Raid.raidEvent): red, "Raid", filled by what is left of the wave's raiders.
bool GameSession::drawRaidBar(GuiGraphics& g, int guiWidth) {
    if (!raid_.active || raid_.wave == 0 || raid_.raiders.empty()) return false;
    float left = 0.0f;
    for (const int id : raid_.raiders) {
        if (const Mob* m = mobSim_->find(id)) left += std::max(0.0f, m->health);
    }
    const int x = (guiWidth - 182) / 2, y = 12;
    const std::string name = services_.language.get("event.minecraft.raid");
    g.text(name, static_cast<float>((guiWidth - g.textWidth(name)) / 2), static_cast<float>(y - 9), 0xFFFFFFFFu, true);
    g.blitSprite("boss_bar/red_background", x, y, 182, 5);
    const int filled = static_cast<int>(182.0f * std::clamp(raid_.total > 0.0f ? left / raid_.total : 0.0f, 0.0f, 1.0f));
    if (filled > 0) {
        g.pushScissor(x, y, x + filled, y + 5);
        g.blitSprite("boss_bar/red_progress", x, y, 182, 5);
        g.popScissor();
    }
    return true;
}

}  // namespace falcon
