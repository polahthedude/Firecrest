// How mobs come and go: the animals a chunk starts with, the monsters that appear where it is dark (NaturalSpawner, in a simpler form), and the ones that fade away.
#include "falcon/world/mob.hpp"
#include "falcon/util/floor.hpp"

#include "falcon/render/mob_renderer.hpp"
#include "falcon/world/player.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

int fl(double v) { return falcon::floorToInt(v); }

struct Choice {
    const char* id;
    int weight;
    int minGroup, maxGroup;
};

// The SpawnerData of each dimension's monster list and of the grassland's animals (weights and group sizes as the game has them).
const std::vector<Choice>& monsters(int dimension) {
    static const std::vector<Choice> overworld = {{"zombie", 95, 4, 4}, {"skeleton", 100, 4, 4}, {"creeper", 100, 4, 4}, {"spider", 100, 4, 4}, {"enderman", 10, 1, 4}};
    static const std::vector<Choice> nether = {{"zombified_piglin", 100, 2, 4}, {"ghast", 50, 1, 1}};
    static const std::vector<Choice> end = {{"enderman", 10, 4, 4}};
    return dimension == 1 ? nether : dimension == 2 ? end : overworld;
}
const std::vector<Choice>& animals() {
    static const std::vector<Choice> list = {{"sheep", 12, 4, 4}, {"pig", 10, 4, 4}, {"chicken", 10, 4, 4}, {"cow", 8, 4, 4}};
    return list;
}

const Choice& pickChoice(const std::vector<Choice>& list, float roll01) {
    int total = 0;
    for (const Choice& c : list) total += c.weight;
    int roll = std::min(total - 1, static_cast<int>(roll01 * static_cast<float>(total)));
    for (const Choice& c : list) {
        if (roll < c.weight) return c;
        roll -= c.weight;
    }
    return list.back();
}

// A place a mob `rows` blocks tall can stand near (x, y, z): air, with a block that holds it up below, room for its body, and nothing liquid or dangerous. `y` is moved to the floor.
bool findFloor(const Level& level, int x, int& y, int z, int rows) {
    if (!level.isLoaded(x, z)) return false;
    const BlockRegistry& registry = blockRegistry();
    for (int tries = 0; tries < 12; ++tries) {
        if (mobBlocks(level.block(x, y, z))) {
            ++y;  // inside rock: climb out
            continue;
        }
        const Block below = level.block(x, y - 1, z);
        if (!mobBlocks(below)) {
            if (y <= kMinY + 1) return false;
            --y;  // in the air: down to the floor
            continue;
        }
        if (mobHazard(below)) return false;
        for (int i = 0; i < rows; ++i) {
            const Block b = level.block(x, y + i, z);
            if (mobBlocks(b) || mobHazard(b) || registry.state(b).has(kStateLiquid)) return false;
        }
        return true;
    }
    return false;
}

// SpawnPlacements for the animals of the land: the tag of the blocks each can start on. ponytail: a parrot does not take the air it may start in.
const char* groundTag(std::string_view id) {
    static constexpr std::pair<std::string_view, const char*> kGround[] = {
        {"armadillo", "armadillo_spawnable_on"}, {"camel", "camels_spawnable_on"}, {"fox", "foxes_spawnable_on"}, {"frog", "frogs_spawnable_on"},
        {"goat", "goats_spawnable_on"}, {"mooshroom", "mooshrooms_spawnable_on"}, {"parrot", "parrots_spawnable_on"}, {"rabbit", "rabbits_spawnable_on"},
        {"turtle", "sand"}, {"wolf", "wolves_spawnable_on"}};
    for (const auto& [name, tag] : kGround) {
        if (name == id) return tag;
    }
    return "animals_spawnable_on";
}

// The chance that one of a herd after its first is a baby (AgeableMobGroupData; a fox's or axolotl's third and later always are, a hoglin's any).
float babyChance(std::string_view id, int before) {
    if (id == "hoglin") return 0.2f;
    if (before == 0 || id == "wolf" || id == "parrot" || id == "bat" || id == "frog") return 0.0f;
    if (id == "fox" || id == "axolotl") return before >= 2 ? 1.0f : 0.0f;
    if (id == "rabbit" || id == "ocelot" || id == "polar_bear") return 1.0f;
    if (id == "strider") return 0.5f;
    if (id == "horse" || id == "donkey" || id == "panda") return 0.2f;
    return 0.05f;
}

// MobCategory.CREATURE: the animals that stay once they are there.
bool isCreature(std::string_view id) {
    static constexpr std::string_view kCreatures[] = {"armadillo", "bee", "camel", "cat", "chicken", "cow", "donkey", "fox", "frog", "goat", "horse", "llama", "mooshroom", "mule", "ocelot",
                                                      "panda", "parrot", "pig", "polar_bear", "rabbit", "sheep", "sniffer", "strider", "trader_llama", "turtle", "wolf"};
    return std::find(std::begin(kCreatures), std::end(kCreatures), id) != std::end(kCreatures);
}

// Room for a mob that floats: a cube of air round it.
// One wider than its block needs room beside it as well (NaturalSpawner: noCollision of its box): without this narrow caves were full of spiders.
bool sidesFree(const Level& level, int x, int y, int z, float width, int rows) {
    const int side = static_cast<int>(std::ceil((static_cast<double>(width) - 1.0) / 2.0 - 1.0e-6));
    for (int dx = -side; dx <= side; ++dx) {
        for (int dz = -side; dz <= side; ++dz) {
            for (int dy = 0; (dx != 0 || dz != 0) && dy < rows; ++dy) {
                if (mobBlocks(level.block(x + dx, y + dy, z + dz))) return false;
            }
        }
    }
    return true;
}

bool airAround(const Level& level, int x, int y, int z, int halfWidth, int rows) {
    for (int dx = -halfWidth; dx <= halfWidth; ++dx) {
        for (int dz = -halfWidth; dz <= halfWidth; ++dz) {
            if (!level.isLoaded(x + dx, z + dz)) return false;
            for (int dy = 0; dy < rows; ++dy) {
                const Block b = level.block(x + dx, y + dy, z + dz);
                if (mobBlocks(b) || mobHazard(b) || blockRegistry().state(b).has(kStateLiquid)) return false;
            }
        }
    }
    return true;
}

}  // namespace

// Monster.isDarkEnoughToSpawn: under the open sky half the tries fail whatever the hour; then the dimension type's two limits.
bool Mobs::darkEnough(const MobTick& in, int sky, int block) {
    if (sky > randomInt(32)) return false;
    if (in.monsterBlockLight < 15 && block > in.monsterBlockLight) return false;
    const int raw = in.thundering ? std::max(block, sky - 10) : in.rawLight(sky, block);
    return raw <= in.monsterLightMin + randomInt(std::max(1, in.monsterLightMax - in.monsterLightMin + 1));
}

// Places up to `count` mobs of a species round a point, each on a spot of its own within five blocks. `monster`: the rules for the dark (not near the player, dark enough); otherwise an
// animal's (on grass, in daylight). `exact`: as NaturalSpawner has it, one try for each, at this very height, a step on from the last. Returns how
// many were placed.
int Mobs::spawnGroup(const std::string& id, int count, int x, int y, int z, const MobTick& in, bool monster, bool exact) {
    const MobSpecies* species = mobSpecies(id);
    if (species == nullptr) return 0;
    float w = 0.6f, h = 1.8f;
    (void)MobRenderer::sizeOf(id, w, h);
    const int rows = std::max(2, static_cast<int>(std::ceil(static_cast<double>(h) - 1.0e-6)));
    const bool flies = (species->traits & kMobFlies) != 0;
    const Level& level = *in.level;
    int placed = 0, school = 0;
    natural_ = true;
    struct Reset {
        bool& flag;
        ~Reset() { flag = false; }
    } reset{natural_};
    for (int i = 0; i < (exact ? count : count * 2) && placed < count; ++i) {
        int gx = x + (i == 0 ? 0 : randomInt(11) - 5), gz = z;
        if (i != 0) gz += randomInt(11) - 5;
        if (exact) {
            x += randomInt(6), x -= randomInt(6);
            z += randomInt(6), z -= randomInt(6);
            gx = x, gz = z;
        }
        if (in.isChunkRendered && !in.isChunkRendered(chunkOf(gx), chunkOf(gz))) continue;
        int gy = y;
        const bool swims = (species->traits & kMobSwims) != 0 || id == "drowned";
        const auto water = [&](int wy) { return blockRegistry().state(level.block(gx, wy, gz)).has(kStateWater); };
        if (swims) {  // (a guardian: in water, feet and head)
            if (!water(gy) || !water(gy + 1)) continue;
        } else if (flies) {  // (a bat needs only its own cell clear: Horizon's bat rule has no room check)
            if (id == "bat" ? mobBlocks(level.block(gx, gy, gz)) : !airAround(level, gx, gy, gz, 2, 4)) continue;
        } else if ((species->traits & kMobLavaWalker) != 0) {  // (a strider: in lava, up to its surface, with air over it)
            const auto lava = [&](int ly) { return blockRegistry().state(level.block(gx, ly, gz)).has(kStateLava); };
            if (!lava(gy)) continue;
            while (lava(gy + 1)) ++gy;
            if (!blockRegistry().isAir(level.block(gx, ++gy, gz))) continue;
        } else if (!findFloor(level, gx, gy, gz, rows) || (exact && gy != y) || !sidesFree(level, gx, gy, gz, w, rows)) {
            continue;
        }
        const double dx = gx + 0.5 - in.player[0], dy = gy - in.player[1], dz = gz + 0.5 - in.player[2];
        int sky = 0, block = 0;
        if (host_.light) host_.light(gx, gy, gz, sky, block);
        if (monster) {
            if (dx * dx + dy * dy + dz * dz < 24.0 * 24.0) continue;
            if (id == "slime") {  // Slime.checkSlimeSpawnRules: a swamp's surface by the moon and the dark, or a slime chunk below y 40
                static constexpr float kMoon[8] = {1.0f, 0.75f, 0.5f, 0.25f, 0.0f, 0.25f, 0.5f, 0.75f};
                const float moon = kMoon[static_cast<std::size_t>((std::max(0LL, in.dayTime) / 24000) % 8)];
                const int raw = in.rawLight(sky, block);
                bool ok = host_.slimeSurface && host_.slimeSurface(gx, gy, gz) && gy > 50 && gy < 70 && random() < 0.5f && random() < moon && raw <= randomInt(8);
                if (!ok) ok = randomInt(10) == 0 && gy < 40 && slimeChunk(chunkOf(gx), chunkOf(gz), worldSeed_);
                if (!ok) continue;
            } else if (id == "magma_cube" || id == "blaze" || id == "breeze" || id == "zoglin") {
                // (MagmaCube.checkMagmaCubeSpawnRules, Monster.checkAnyLightMonsterSpawnRules)
            } else if (id == "ghast") {  // Ghast.checkGhastSpawnRules
                if (randomInt(20) != 0) continue;
            } else if (id == "zombified_piglin" || id == "piglin" || id == "hoglin") {  // (their own rules: any light, but not on a crimson forest's growths)
                if (blockRegistry().type(level.block(gx, gy - 1, gz)).name == "nether_wart_block") continue;
            } else if (id == "pillager") {  // PatrollingMonster.checkPatrollingMonsterSpawnRules: block light 8 or less, any sky (an outpost by day)
                if (block > 8) continue;
            } else if (id == "drowned") {  // Drowned.checkDrownedSpawnRules: in the dark, one try in 15 in a river, else one in 40 and well under the sea's surface
                const bool river = host_.biomeIn && host_.biomeIn(gx, gy, gz, "more_frequent_drowned_spawns");
                if (!water(gy - 1) || randomInt(river ? 15 : 40) != 0 || (!river && gy >= 63 - 5)) continue;
                if (!darkEnough(in, sky, block)) continue;
            } else if (swims) {  // Guardian.checkGuardianSpawnRules: any light; where the sky shows through the water, one time in twenty
                if (sky >= 14 && randomInt(20) != 0) continue;
            } else if (!darkEnough(in, sky, block)) {
                continue;
            }
            if ((id == "husk" || id == "parched" || id == "camel_husk") && sky < 15) continue;  // (Husk, Parched, CamelHusk: Monster rules and the sky seen from it)
            // Monster.checkColdVariantSpawnRules: the sky seen from it too, but in the biomes of #spawns_cold_variants_underground (the Ice Caves).
            // ponytail: under powder snow counts as under a roof.
            if ((id == "stray" || id == "frostbite") && sky < 15 && !(host_.biomeIn && host_.biomeIn(gx, gy, gz, "spawns_cold_variants_underground"))) continue;
        } else if (swims) {  // SpawnPlacements for the water: checkSurfaceWaterAnimalSpawnRules (13 below sea level up to it, water above), a glow
                             // squid's (33 below sea level or deeper, no light at all), an axolotl's (on #axolotls_spawnable_on: clay)
            if (id == "glow_squid") {
                if (gy > 63 - 33 || sky > 0 || block > 0) continue;
            } else if (id == "axolotl") {
                if (blockRegistry().type(level.block(gx, gy - 1, gz)).name != "clay") continue;
            } else if (gy < 63 - 13 || gy > 63 || (id == "nautilus" && (gy < 63 - 25 || gy > 63 - 5))) {  // (Nautilus.checkNautilusSpawnRules: 5 to 25 below)
                continue;
            }
        } else if (id == "bat") {  // Bat.checkBatSpawnRules (Horizon's spawn_rules.rs): under the surface, half the tries, and the light less the night at most a random 0..3
            static constexpr const char* kBatFloor[] = {"stone", "granite", "diorite", "andesite", "tuff", "deepslate"};  // ponytail: bats_spawnable_on (#base_stone_overworld) written in
            const int top = host_.surfaceY ? host_.surfaceY(gx, gz) : 80;
            if (gy >= top) continue;
            if (random() < 0.5f) continue;
            if (in.rawLight(sky, block) > randomInt(4)) continue;
            const std::string& below = blockRegistry().type(level.block(gx, gy - 1, gz)).name;
            if (std::none_of(std::begin(kBatFloor), std::end(kBatFloor), [&](const char* f) { return below == f; })) continue;
        } else {
            if ((species->traits & kMobLavaWalker) == 0) {
                const Block below = level.block(gx, gy - 1, gz);
                const bool ground = flies || (host_.blockInTag ? host_.blockInTag(groundTag(id), below) || (id == "polar_bear" && host_.blockInTag("polar_bears_spawnable_on_alternate", below) && host_.biomeIn &&
                                                                                                                     host_.biomeIn(gx, gy, gz, "polar_bears_spawn_on_alternate_blocks"))
                                                              : blockRegistry().type(below).name == "grass_block");
                if (std::max(sky, block) < 9 || !ground || (id == "turtle" && gy >= 63 + 4)) continue;
            }
            if (dx * dx + dz * dz < 8.0 * 8.0) continue;
        }
        if (Mob* s = spawn(id, gx + 0.5, gy, gz + 0.5)) {
            if (const float chance = isCreature(id) || id == "axolotl" || id == "hoglin" ? babyChance(id, placed) : 0.0f; s->passenger == 0 && chance > 0.0f && random() <= chance) {
                s->growth = -24000;
                s->fitSize();
            }
            ++placed;
            // (AbstractSchoolingFish.finalizeSpawn: a group of fish is a school, the first its leader)
            if (id == "cod" || id == "salmon" || id == "tropical_fish") {
                const int sid = s->id;
                if (school == 0) school = sid;
                else if (Mob* lead = find(school)) s->leader = school, ++lead->schoolSize, s->variant = lead->variant;  // (TropicalFishGroupData: one kind)
            }
            if (id == "husk" && monster && airAround(level, gx, gy, gz, 1, 3) && random() < 0.1f) {  // Husk.finalizeSpawn: each husk tries where a camel husk fits, one in ten: it rides one, a parched behind it
                s->mainHand = "iron_spear";
                const int husk = s->id;
                if (Mob* camel = spawn("camel_husk", gx + 0.5, gy, gz + 0.5)) {
                    const int camelId = camel->id;
                    (void)seatRider(*camel, *find(husk));
                    if (Mob* parched = spawn("parched", gx + 0.5, gy, gz + 0.5)) (void)seatRider(*find(camelId), *parched);  // (behind it)
                }
            }
        }
    }
    return placed;
}

void Mobs::despawn(const MobTick& in) {
    for (Mob& m : mobs_) {
        if (m.dead()) continue;
        if (m.species && (m.species->traits & kMobDragon) != 0) continue;
        const int mcx = chunkOf(fl(m.x));
        const int mcz = chunkOf(fl(m.z));
        if (!m.persistent && in.isChunkRendered && !in.isChunkRendered(mcx, mcz)) {  // (a persistent one waits, frozen, for its chunk)
            m.health = 0.0f;
            m.deathTime = 100;  // (gone: despawn in unrendered chunks)
            continue;
        }
        const std::string_view sid = m.species->id;
        const bool ambient = sid == "cod" || sid == "salmon" || sid == "tropical_fish" || sid == "pufferfish";  // (MobCategory.WATER_AMBIENT: gone beyond 64)
        const bool water = ambient || sid == "squid" || sid == "glow_squid" || sid == "dolphin" || sid == "axolotl" || sid == "bat" ||
                           ((sid == "nautilus" || sid == "zombie_nautilus") && !m.tamed);  // (water and ambient categories are not persistent)
        if (m.persistent || (sid == "enderman" && !m.carried.isEmpty()) || isCreature(sid) || (m.species->kind == MobKind::Passive && !water)) continue;
        const double dx = m.x - in.player[0], dy = m.y - in.player[1], dz = m.z - in.player[2];
        double distSq = dx * dx + dy * dy + dz * dz;
        if (second_ != nullptr) {
            const double ex = m.x - second_->player[0], ey = m.y - second_->player[1], ez = m.z - second_->player[2];
            distSq = std::min(distSq, ex * ex + ey * ey + ez * ez);
        }
        const double maxDist = std::min(ambient ? 64.0 : 128.0, in.renderDistance > 0 ? static_cast<double>(in.renderDistance) * 16.0 : 128.0);
        // Mob.checkDespawn: beyond render distance / 128 blocks at once; beyond 32, after half a minute, one tick in 800.
        if (distSq > maxDist * maxDist || distSq > 128.0 * 128.0 || (distSq > 32.0 * 32.0 && m.age > 600 && m.target == 0 && randomInt(800) == 0)) {
            m.health = 0.0f;
            m.deathTime = 100;  // (gone: no drops, no sound)
        }
    }
}

// NaturalSpawner.getRandomSpawnMobAt: a species from the biome's list for the category, by weight, and a group size. False when there is no table;
// `id` empty when the list is empty or the species is one Falcon does not have.
bool Mobs::pickFromTable(const char* category, int x, int y, int z, std::string& id, int& count) {
    if (!host_.spawnTable) return false;
    const std::vector<MobSpawnChoice>* list = host_.spawnTable(category, x, y, z);
    if (list == nullptr) return false;
    id.clear();
    int total = 0;
    for (const MobSpawnChoice& c : *list) total += c.weight;
    if (total <= 0) return true;
    int roll = randomInt(total);
    for (const MobSpawnChoice& c : *list) {
        if (roll < c.weight) {
            if (mobSpecies(c.id) == nullptr) return true;
            id = c.id;
            count = c.minCount + randomInt(std::max(1, c.maxCount - c.minCount + 1));
            return true;
        }
        roll -= c.weight;
    }
    return true;
}

namespace {
// MobCategory, with how many of each there may be round a player.
struct Category {
    const char* name;
    int cap;
};
constexpr Category kCategories[] = {{"monster", 70}, {"creature", 10}, {"ambient", 15}, {"axolotls", 5}, {"underground_water_creature", 5}, {"water_creature", 5}, {"water_ambient", 20}};
constexpr std::size_t kCategoryCount = std::size(kCategories);

std::size_t categoryOf(const MobSpecies& s) {  // (kCategoryCount: MISC, not counted)
    const std::string_view id = s.id;
    if (isCreature(id)) return 1;
    if (id == "bat") return 2;
    if (id == "axolotl") return 3;
    if (id == "glow_squid") return 4;
    if (id == "squid" || id == "dolphin" || id == "nautilus") return 5;
    if (id == "cod" || id == "salmon" || id == "tropical_fish" || id == "pufferfish") return 6;
    return s.kind != MobKind::Passive ? 0 : kCategoryCount;
}
}  // namespace

// NaturalSpawner.spawnForChunk: every tick each chunk round the player has a go for every category that is below its cap (animals only once
// in 400 ticks), at one height of one of its columns: up to three packs that start there. Most heights are rock or air, so that is looked at first.
// ponytail: the cap is the game's times the share of its 289 chunks that are there, so a short view has as many mobs to a chunk, not to a player.
void Mobs::naturalSpawning(const MobTick& in) {
    if (!in.spawnMobs || in.spectating) return;  // (ChunkMap.playerIsCloseEnoughForSpawning: round a player in creative they do come)
    const bool pack = in.dimension > 2;  // (a data pack's dimension: only what its biomes' lists name, capped as in the Overworld)
    const int r = std::min(in.renderDistance > 0 ? in.renderDistance : 8, 8), side = 2 * r + 1, chunks = side * side;
    std::array<int, kCategoryCount + 1> count{};
    for (const Mob& m : mobs_) {
        if (!m.dead() && !m.persistent) ++count[categoryOf(*m.species)];
    }
    std::array<bool, kCategoryCount> open{};
    const auto below = [&](std::size_t c) { return count[c] < std::max(1, kCategories[c].cap * chunks / 289); };
    for (std::size_t c = 0; c < kCategoryCount; ++c) {
        const bool here = c == 0 ? in.spawnMonsters && in.difficulty != 0 : c == 1 ? in.dimension != 2 && tickCount_ % 400 == 0 : in.dimension == 0 || pack;
        open[c] = here && below(c);
    }
    if (std::none_of(open.begin(), open.end(), [](bool o) { return o; })) return;
    const Level& level = *in.level;
    const BlockRegistry& registry = blockRegistry();
    const int pcx = chunkOf(fl(in.player[0])), pcz = chunkOf(fl(in.player[2]));
    const int first = randomInt(chunks);  // (the chunks take their turns from a random one on, 101 apart: the last ones may find the cap reached)
    for (int k = 0; k < chunks; ++k) {
        const int n = (first + k * 101) % chunks, cx = pcx - r + n % side, cz = pcz - r + n / side;
        if (in.isChunkRendered && !in.isChunkRendered(cx, cz)) continue;
        for (std::size_t c = 0; c < kCategoryCount; ++c) {
            if (!open[c]) continue;
            const int x = cx * 16 + randomInt(16);
            const int z = cz * 16 + randomInt(16);
            if (!level.isLoaded(x, z)) break;
            // (WORLD_SURFACE counts water: over the sea the top is the sea's surface, so a monument's water is in reach)
            const int top = pack && in.roof > 0 ? in.roof : pack ? std::max(host_.surfaceY ? host_.surfaceY(x, z) : 80, in.minY) : in.dimension == 1 ? 126 : in.dimension == 2 ? 98 : std::max(host_.surfaceY ? host_.surfaceY(x, z) : 80, c == 1 ? kMinY : 62);
            const int bottom = pack ? in.minY : in.dimension == 0 ? kMinY : in.dimension == 1 ? 0 : 40;
            const int y = bottom + randomInt(std::max(2, top + 2 - bottom));
            if (y <= kMinY) continue;
            const Block at = level.block(x, y, z);
            if (mobBlocks(at)) continue;
            const bool water = registry.state(at).has(kStateWater), lava = registry.state(at).has(kStateLava);
            if (c >= 3 ? !water : !(water && c == 0) && !(lava && c == 1) && !mobBlocks(level.block(x, y - 1, z))) continue;
            const auto far = [&](const std::array<double, 3>& p) {
                const double dx = x + 0.5 - p[0], dy = y - p[1], dz = z + 0.5 - p[2];
                return dx * dx + dy * dy + dz * dz >= 24.0 * 24.0;  // (isRightDistanceToPlayerAndSpawnPoint)
            };
            if (!far(in.player) || (second_ != nullptr && !(far(first_->player) && far(second_->player))) || (in.worldSpawn && !far(*in.worldSpawn))) continue;
            int cluster = 0;
            for (int pack = 0; pack < 3; ++pack) {
                std::string id;
                int size = 0;
                if (!pickFromTable(kCategories[c].name, x, y, z, id, size)) {  // (no biome table)
                    if (pack) continue;
                    if (c == 0) {
                        const Choice& choice = pickChoice(monsters(in.dimension), random());
                        id = choice.id;
                        size = choice.minGroup + randomInt(choice.maxGroup - choice.minGroup + 1);
                    } else if (c == 2) {
                        id = "bat", size = 8;
                    }
                }
                if (id.empty()) continue;  // (the biome has none, or one Falcon does not have)
                const int placed = spawnGroup(id, size, x, y, z, in, c == 0, true);
                cluster += placed;
                count[c] += placed;
                if (cluster >= (id == "ghast" ? 1 : id == "salmon" ? 5 : id == "wolf" || c == 6 ? 8 : 4)) break;  // (getMaxSpawnClusterSize)
            }
            open[c] = below(c);
        }
    }
}

// The animals a chunk starts with (NaturalSpawner.spawnMobsForChunkGeneration): a chunk the player comes near for the first time has one chance in ten of a herd on its grass.
void Mobs::populateChunks(const MobTick& in) {
    if (tickCount_ % 10 != 0 || !in.spawnMobs) return;
    const Level& level = *in.level;
    const int pcx = chunkOf(fl(in.player[0])), pcz = chunkOf(fl(in.player[2]));
    const int r = in.renderDistance > 0 ? std::min(in.renderDistance, 6) : 6;
    for (int cx = pcx - r; cx <= pcx + r; ++cx) {
        for (int cz = pcz - r; cz <= pcz + r; ++cz) {
            if (in.isChunkRendered && !in.isChunkRendered(cx, cz)) continue;
            if (populated_.count({cx, cz}) != 0) continue;
            // (every neighbour has to be there too, so the herd's ground and the light are final)
            bool ready = true;
            for (int ox = -1; ox <= 1 && ready; ++ox) {
                for (int oz = -1; oz <= 1 && ready; ++oz) ready = level.chunk({cx + ox, cz + oz}) != nullptr && level.chunk({cx + ox, cz + oz})->light != nullptr;
            }
            if (!ready) continue;
            populated_.emplace(cx, cz);
            if (in.dimension == 0) populateNests(cx, cz, level);
            if (in.dimension == 2 || random() >= 0.1f) continue;
            const int x = cx * 16 + randomInt(16), z = cz * 16 + randomInt(16);
            const bool pack = in.dimension > 2;
            int top = (in.dimension == 0 || pack) && host_.surfaceY ? host_.surfaceY(x, z) : 80;
            if (in.dimension == 1 || (pack && in.roof > 0)) {  // (getTopNonCollidingPos under a roof: down to the first air, and through it)
                top = pack ? in.roof : 126;
                while (top > 1 && !blockRegistry().isAir(level.block(x, top, z))) --top;
                while (top > 1 && blockRegistry().isAir(level.block(x, top, z))) --top;
                std::string id;
                int count = 0;
                if (pickFromTable("creature", x, top, z, id, count) && !id.empty()) spawnGroup(id, count, x, top, z, in, false);
                continue;
            }
            std::string id;
            int count = 0;
            if (!pickFromTable("creature", x, top + 1, z, id, count)) {
                if (pack) continue;
                const Choice& choice = pickChoice(animals(), random());
                id = choice.id;
                count = choice.minGroup + randomInt(choice.maxGroup - choice.minGroup + 1);
            }
            if (!id.empty()) spawnGroup(id, count, x, top + 2, z, in, false);
        }
    }
}

}  // namespace falcon
