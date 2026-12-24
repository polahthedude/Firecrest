// How mobs come and go: the animals a chunk starts with, the monsters that appear where it is dark (NaturalSpawner, in a simpler form), and the ones that fade away.
#include "falcon/world/mob.hpp"

#include "falcon/render/mob_renderer.hpp"
#include "falcon/world/player.hpp"

#include <algorithm>
#include <cmath>

namespace falcon {
namespace {

int fl(double v) { return static_cast<int>(std::floor(v)); }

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

// SpawnPlacements for the animals of the land: the tag of the blocks each can start on. ponytail: a polar bear takes the frozen oceans' ice in any
// biome, a parrot not the air it may start in.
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

// Places up to `count` mobs of a species round a point, each on a spot of its own within five blocks. `monster`: the rules for the dark (not near the player, dark enough); otherwise an
// animal's (on grass, in daylight). Returns how many were placed.
int Mobs::spawnGroup(const std::string& id, int count, int x, int y, int z, const MobTick& in, bool monster) {
    const MobSpecies* species = mobSpecies(id);
    if (species == nullptr) return 0;
    float w = 0.6f, h = 1.8f;
    (void)MobRenderer::sizeOf(id, w, h);
    const int rows = std::max(2, static_cast<int>(std::ceil(static_cast<double>(h) - 1.0e-6)));
    const bool flies = (species->traits & kMobFlies) != 0;
    const Level& level = *in.level;
    int placed = 0, school = 0;
    for (int i = 0; i < count * 2 && placed < count; ++i) {
        const int gx = x + (i == 0 ? 0 : randomInt(11) - 5), gz = z + (i == 0 ? 0 : randomInt(11) - 5);
        if (in.isChunkRendered && !in.isChunkRendered(chunkOf(gx), chunkOf(gz))) continue;
        int gy = y;
        const bool swims = (species->traits & kMobSwims) != 0;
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
        } else if (!findFloor(level, gx, gy, gz, rows)) {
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
                const int raw = std::max(std::max(0, sky - static_cast<int>(std::lround(in.darkSteps))), block);
                bool ok = host_.slimeSurface && host_.slimeSurface(gx, gy, gz) && gy > 50 && gy < 70 && random() < 0.5f && random() < moon && raw <= randomInt(8);
                if (!ok) ok = randomInt(10) == 0 && gy < 40 && slimeChunk(chunkOf(gx), chunkOf(gz), worldSeed_);
                if (!ok) continue;
            } else if (id == "magma_cube") {
                // (MagmaCube.checkMagmaCubeSpawnRules: any light)
            } else if (id == "pillager") {  // PatrollingMonster.checkPatrollingMonsterSpawnRules: block light 8 or less, any sky (an outpost by day)
                if (block > 8) continue;
            } else if (swims) {  // Guardian.checkGuardianSpawnRules: any light; where the sky shows through the water, one time in twenty
                if (sky >= 14 && randomInt(20) != 0) continue;
            } else if (in.dimension == 0) {  // Monster.isDarkEnoughToSpawnMonsters: no block light at all, and the sky's under what the night leaves
                const int effective = std::max(0, sky - static_cast<int>(std::lround(in.darkSteps)));
                if (block > 0 || effective > randomInt(8)) continue;
            } else if (in.dimension == 2 && block > 7) {
                continue;
            }
            if ((id == "husk" || id == "parched" || id == "camel_husk") && sky < 15) continue;  // (Husk, Parched, CamelHusk: Monster rules and the sky seen from it)
            // Monster.checkColdVariantSpawnRules: the sky seen from it too, but in the biomes of #spawns_cold_variants_underground (the Ice Caves).
            // ponytail: under powder snow counts as under a roof.
            if ((id == "stray" || id == "frostbite") && sky < 15 && !(host_.coldUnderground && host_.coldUnderground(gx, gy, gz))) continue;
        } else if (swims) {  // SpawnPlacements for the water: checkSurfaceWaterAnimalSpawnRules (13 below sea level up to it, water above), a glow
                             // squid's (33 below sea level or deeper, no light at all), an axolotl's (on #axolotls_spawnable_on: clay)
            if (id == "glow_squid") {
                if (gy > 63 - 33 || sky > 0 || block > 0) continue;
            } else if (id == "axolotl") {
                if (blockRegistry().type(level.block(gx, gy - 1, gz)).name != "clay") continue;
            } else if (gy < 63 - 13 || gy > 63) {
                continue;
            }
        } else if (id == "bat") {  // Bat.checkBatSpawnRules (Horizon's spawn_rules.rs): under the surface, half the tries, and the light less the night at most a random 0..3
            static constexpr const char* kBatFloor[] = {"stone", "granite", "diorite", "andesite", "tuff", "deepslate"};  // ponytail: bats_spawnable_on (#base_stone_overworld) written in
            const int top = host_.surfaceY ? host_.surfaceY(gx, gz) : 80;
            if (gy >= top) continue;
            if (random() < 0.5f) continue;
            if (std::max(block, sky - static_cast<int>(std::lround(in.darkSteps))) > randomInt(4)) continue;
            const std::string& below = blockRegistry().type(level.block(gx, gy - 1, gz)).name;
            if (std::none_of(std::begin(kBatFloor), std::end(kBatFloor), [&](const char* f) { return below == f; })) continue;
        } else {
            if ((species->traits & kMobLavaWalker) == 0) {
                const Block below = level.block(gx, gy - 1, gz);
                const bool ground = flies || (host_.blockInTag ? host_.blockInTag(groundTag(id), below) || (id == "polar_bear" && host_.blockInTag("polar_bears_spawnable_on_alternate", below))
                                                              : blockRegistry().type(below).name == "grass_block");
                if (std::max(sky, block) < 9 || !ground || (id == "turtle" && gy >= 63 + 4)) continue;
            }
            if (dx * dx + dz * dz < 8.0 * 8.0) continue;
        }
        if (Mob* s = spawn(id, gx + 0.5, gy, gz + 0.5)) {
            if (const float chance = isCreature(id) || id == "axolotl" || id == "hoglin" ? babyChance(id, placed) : 0.0f; chance > 0.0f && random() <= chance) {
                s->growth = -24000;
                s->width *= 0.5f;
                s->height *= 0.5f;
            }
            ++placed;
            // (AbstractSchoolingFish.finalizeSpawn: a group of fish is a school, the first its leader)
            if (id == "cod" || id == "salmon" || id == "tropical_fish") {
                const int sid = s->id;
                if (school == 0) school = sid;
                else if (Mob* lead = find(school)) s->leader = school, ++lead->schoolSize, s->variant = lead->variant;  // (TropicalFishGroupData: one kind)
            }
            if (id == "husk" && monster && airAround(level, gx, gy, gz, 1, 3) && random() < 0.1f) {  // Husk.finalizeSpawn: each husk tries where a camel husk fits, one in ten, a parched on it
                s->mainHand = "iron_spear";
                if (Mob* camel = spawn("camel_husk", gx + 0.5, gy, gz + 0.5)) {
                    const int camelId = camel->id;
                    if (Mob* parched = spawn("parched", gx + 0.5, gy, gz + 0.5)) {
                        const int rider = parched->id;
                        find(rider)->vehicle = camelId;  // ponytail: the camel's one seat takes the parched; the husk stays on foot (Horizon seats both)
                        find(camelId)->passenger = rider;
                    }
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
        const double distSq = dx * dx + dy * dy + dz * dz;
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

// NaturalSpawner for the water categories (water_creature 5, underground_water_creature 5, water_ambient 20, axolotls 5), any difficulty:
// a cap scaled by the chunks round the player (cap x chunks / 289, as the game's per-player cap), a category a go in turn, a spot in a chunk
// in reach at a height its rules can take. ponytail: one try every 2 ticks, not one per chunk a tick; it fills the cap more slowly.
void Mobs::waterSpawning(const MobTick& in) {
    if (!in.spawnMobs || in.dimension != 0 || tickCount_ % 2 != 0) return;
    static constexpr const char* kCategory[4] = {"water_creature", "underground_water_creature", "water_ambient", "axolotls"};
    static constexpr int kCap[4] = {5, 5, 20, 5};
    const int c = static_cast<int>(tickCount_ / 2 % 4);
    const auto inCategory = [&](std::string_view id) {
        if (c == 0) return id == "squid" || id == "dolphin" || id == "nautilus";
        if (c == 1) return id == "glow_squid";
        if (c == 2) return id == "cod" || id == "salmon" || id == "tropical_fish" || id == "pufferfish";
        return id == "axolotl";
    };
    const int r = std::min(in.renderDistance > 0 ? in.renderDistance : 8, 8);
    int count = 0;
    for (const Mob& m : mobs_) count += !m.dead() && inCategory(m.species->id) ? 1 : 0;
    if (count >= std::max(1, kCap[c] * (2 * r + 1) * (2 * r + 1) / 289)) return;
    const int cx = chunkOf(fl(in.player[0])) + randomInt(2 * r + 1) - r, cz = chunkOf(fl(in.player[2])) + randomInt(2 * r + 1) - r;
    if (in.isChunkRendered && !in.isChunkRendered(cx, cz)) return;
    const int x = cx * 16 + randomInt(16), z = cz * 16 + randomInt(16);
    if (!in.level->isLoaded(x, z)) return;
    const double dx = x + 0.5 - in.player[0], dz = z + 0.5 - in.player[2];
    if (dx * dx + dz * dz < 24.0 * 24.0) return;  // (NaturalSpawner.isRightDistanceToPlayerAndSpawnPoint)
    const int y = c == 1 ? kMinY + 1 + randomInt(63 - 33 - kMinY) : c == 3 ? kMinY + 1 + randomInt(63 - kMinY) : 63 - 13 + randomInt(14);
    std::string id;
    int n = 0;
    if (!pickFromTable(kCategory[c], x, y, z, id, n) || id.empty()) return;
    if (id == "nautilus" && (y < 63 - 25 || y > 63 - 5)) return;  // (Nautilus.checkNautilusSpawnRules: 5 to 25 below the sea's surface)
    spawnGroup(id, n, x, y, z, in, false);
}

// NaturalSpawner for the ambient category (bats): a cap of 15 (Horizon's mod-vocab: AMBIENT, 15 in vanilla) scaled by the chunks round the player,
// as for the water. The group is the biome's ambient list (the game's data: bat, 8 in plains and desert). ponytail: one try every 2 ticks;
// with no biome table, bats in groups of 8 wherever it lands.
void Mobs::batSpawning(const MobTick& in) {
    if (!in.spawnMobs || in.dimension != 0 || tickCount_ % 2 != 0) return;
    const int r = std::min(in.renderDistance > 0 ? in.renderDistance : 8, 8);
    int count = 0;
    for (const Mob& m : mobs_) count += !m.dead() && std::string_view(m.species->id) == "bat" ? 1 : 0;
    if (count >= std::max(1, 15 * (2 * r + 1) * (2 * r + 1) / 289)) return;
    const int cx = chunkOf(fl(in.player[0])) + randomInt(2 * r + 1) - r;
    const int cz = chunkOf(fl(in.player[2])) + randomInt(2 * r + 1) - r;
    if (in.isChunkRendered && !in.isChunkRendered(cx, cz)) return;
    const int x = cx * 16 + randomInt(16);
    const int z = cz * 16 + randomInt(16);
    const int top = host_.surfaceY ? host_.surfaceY(x, z) : 80;
    const int y = kMinY + 1 + randomInt(std::max(2, top - kMinY - 1));  // (spawnGroup keeps it under the surface and on stone)
    if (!in.level->isLoaded(x, z)) return;
    const double dx = x + 0.5 - in.player[0], dz = z + 0.5 - in.player[2];
    if (dx * dx + dz * dz < 24.0 * 24.0) return;  // (NaturalSpawner.isRightDistanceToPlayerAndSpawnPoint)
    std::string id;
    int n = 8;
    if (!pickFromTable("ambient", x, y, z, id, n)) id = "bat";  // (no table: the plains' group)
    if (id == "bat") spawnGroup("bat", n, x, y, z, in, false);
}

// NaturalSpawner for the creature category: once in 400 ticks every chunk round the player has a go at one height of one column, while there
// are fewer animals than 10 (scaled by the chunks, as for the water). A height is worth a try only on the ground, or in the Nether's lava, so
// that is what is drawn. ponytail: only the top of a column, not ground under an overhang.
void Mobs::creatureSpawning(const MobTick& in) {
    if (!in.spawnMobs || in.dimension == 2 || tickCount_ % 400 != 0) return;
    const int r = std::min(in.renderDistance > 0 ? in.renderDistance : 8, 8);
    const int cap = std::max(1, 10 * (2 * r + 1) * (2 * r + 1) / 289);
    int count = 0;
    for (const Mob& m : mobs_) count += !m.dead() && !m.persistent && isCreature(m.species->id) ? 1 : 0;
    const int pcx = chunkOf(fl(in.player[0])), pcz = chunkOf(fl(in.player[2]));
    for (int cx = pcx - r; cx <= pcx + r; ++cx) {
        for (int cz = pcz - r; cz <= pcz + r && count < cap; ++cz) {
            if (in.isChunkRendered && !in.isChunkRendered(cx, cz)) continue;
            const int x = cx * 16 + randomInt(16), z = cz * 16 + randomInt(16);
            const int top = in.dimension == 1 ? 127 : host_.surfaceY ? host_.surfaceY(x, z) : 80;
            const int y = (in.dimension == 1 ? 0 : kMinY) + randomInt(in.dimension == 1 ? 129 : top + 2 - kMinY + 1);
            if ((in.dimension == 0 && y != top + 1) || !in.level->isLoaded(x, z)) continue;
            const double dx = x + 0.5 - in.player[0], dz = z + 0.5 - in.player[2];
            if (dx * dx + dz * dz < 24.0 * 24.0) continue;
            std::string id;
            int n = 0;
            if (pickFromTable("creature", x, y, z, id, n) && !id.empty()) count += spawnGroup(id, n, x, y, z, in, false);
        }
    }
}

void Mobs::naturalSpawning(const MobTick& in) {
    waterSpawning(in);
    batSpawning(in);
    creatureSpawning(in);
    if (!in.spawnMobs || !in.spawnMonsters || in.difficulty == 0 || !in.playerTargetable) return;
    if (tickCount_ % 2 != 0) return;
    int hostile = 0;
    for (const Mob& m : mobs_) {
        if (m.species->kind != MobKind::Passive && !isCreature(m.species->id) && !m.dead() && !m.persistent) ++hostile;
    }
    if (hostile >= 70) return;
    const Level& level = *in.level;
    const double maxRadius = in.renderDistance > 0 ? std::max(24.0, (static_cast<double>(in.renderDistance) - 0.5) * 16.0) : 100.0;
    if (maxRadius <= 24.0) return;
    for (int attempt = 0; attempt < 6; ++attempt) {
        const double angle = static_cast<double>(random()) * 6.283185307179586;
        const double radius = 24.0 + static_cast<double>(random()) * (maxRadius - 24.0);
        const int x = fl(in.player[0] + std::cos(angle) * radius), z = fl(in.player[2] + std::sin(angle) * radius);
        const int cx = chunkOf(x), cz = chunkOf(z);
        if (in.isChunkRendered && !in.isChunkRendered(cx, cz)) continue;
        if (in.isChunkVisible && !in.isChunkVisible(cx, cz)) continue;
        if (!level.isLoaded(x, z)) continue;
        int y;
        if (in.dimension == 0) {
            // (WORLD_SURFACE counts water: over the sea the top is the sea's surface, so a monument's water is in reach)
            const int top = std::max(host_.surfaceY ? host_.surfaceY(x, z) : 80, 62);
            y = kMinY + 1 + randomInt(std::max(2, top + 2 - kMinY));
        } else if (in.dimension == 1) {
            y = 1 + randomInt(120);
        } else {
            y = 40 + randomInt(60);
        }
        std::string id;
        int count = 0;
        if (!pickFromTable("monster", x, y, z, id, count)) {
            const Choice& choice = pickChoice(monsters(in.dimension), random());
            id = choice.id;
            count = choice.minGroup + randomInt(choice.maxGroup - choice.minGroup + 1);
        }
        if (id.empty()) continue;  // (the biome spawns no monster, or one Falcon does not have)
        if (spawnGroup(id, count, x, y, z, in, true) > 0) break;  // (one pack a go)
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
            if (in.isChunkVisible && !in.isChunkVisible(cx, cz)) continue;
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
            int top = in.dimension == 0 && host_.surfaceY ? host_.surfaceY(x, z) : 80;
            if (in.dimension == 1) {  // (getTopNonCollidingPos under a roof: down to the first air, and through it)
                top = 126;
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
                const Choice& choice = pickChoice(animals(), random());
                id = choice.id;
                count = choice.minGroup + randomInt(choice.maxGroup - choice.minGroup + 1);
            }
            if (!id.empty()) spawnGroup(id, count, x, top + 2, z, in, false);
        }
    }
}

}  // namespace falcon
