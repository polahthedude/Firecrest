// The ten pillars of the End (world/nether_decoration.hpp).
#include "falcon/game/respawn_anchor.hpp"
#include "falcon/game/advancements.hpp"
#include <filesystem>
#include <fstream>
#include "falcon/game/vault.hpp"
#include "falcon/world/nether_decoration.hpp"
#include "test_logic.hpp"

#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>
#include <vector>

using namespace falcon;

void testEndSpikes() {
    const auto spikes = endSpikes(12345);
    std::vector<int> heights, radii;
    int guarded = 0;
    for (const EndSpike& s : spikes) {
        heights.push_back(s.height);
        radii.push_back(s.radius);
        guarded += s.guarded ? 1 : 0;
        // On a ring of about 42 blocks.
        const double distance = std::sqrt(static_cast<double>(s.centerX * s.centerX + s.centerZ * s.centerZ));
        LCHECK(distance > 40.0 && distance < 43.0);
    }
    std::sort(heights.begin(), heights.end());
    for (int i = 0; i < 10; ++i) LCHECK(heights[static_cast<std::size_t>(i)] == 76 + 3 * i);  // 76, 79 ... 103, each once
    std::sort(radii.begin(), radii.end());
    LCHECK(radii.front() == 2 && radii.back() == 5);
    LCHECK(guarded == 2);  // two pillars have cages
    // The seed shuffles which is which, but the same seed gives the same End.
    const auto again = endSpikes(12345);
    for (std::size_t i = 0; i < spikes.size(); ++i) LCHECK(spikes[i].height == again[i].height);
}

void testExitPortal() {
    // The middle of the End island: end stone with its top at y 48, air above; a frame is made (the fight begins), then lit (the dragon dies).
    const auto registry = BlockRegistry::makeMinimal();
    const Block bedrock = *registry->find("bedrock"), endStone = *registry->find("end_stone"), portal = *registry->find("end_portal");
    std::map<std::tuple<int, int, int>, Block> world;
    const auto at = [&](int x, int y, int z) -> Block {
        const auto it = world.find({x, y, z});
        if (it != world.end()) return it->second;
        return (x == 0 && z == 0 && y <= 48) ? endStone : Block::Air;
    };
    const auto put = [&](int x, int y, int z, Block b) { world[{x, y, z}] = b; };

    const int first = makeEndExitPortal(*registry, at, put, false);
    LCHECK(first > 30 && first < 80);
    LCHECK(at(0, first, 0) == bedrock);             // the column in the middle
    LCHECK(at(3, first, 0) == bedrock);             // the ring around it
    LCHECK(at(1, first, 0) == Block::Air);          // unlit while the dragon lives
    LCHECK(at(0, first - 1, 0) == bedrock);         // the dish under it

    const int second = makeEndExitPortal(*registry, at, put, true);
    LCHECK(second == first);  // lit in the dish that is there, not on a second portal above its column
    int litLevels = 0;
    for (int y = 30; y < 90; ++y)
        if (at(0, y, 0) == portal || at(1, y, 0) == portal) ++litLevels;
    LCHECK(litLevels == 1);  // the portal is one ring at one level
    LCHECK(findEndExitPortal(*registry, at) == first && endExitPortalWhole(*registry, at, first, true) && !endExitPortalWhole(*registry, at, first, false));
    put(-3, first, 0, Block::Air);  // (one made while a chunk of it was not loaded)
    LCHECK(findEndExitPortal(*registry, at) == first && !endExitPortalWhole(*registry, at, first, true));
}

void testDragonRespawn() {
    // The dragon brought back (DragonRespawnClock): the beams go to the middle, the ten pillars are built again in turn with the beam
    // on each first, and the dragon is there at the end.
    DragonRespawnClock clock;
    std::vector<int> beams, rebuilt;
    int ticks = 0;
    bool done = false;
    while (!done && ticks < 1000) {
        const DragonRespawnStep step = clock.tick();
        ++ticks;
        if (step.beam != -2) beams.push_back(step.beam);
        if (step.rebuild >= 0) rebuilt.push_back(step.rebuild);
        done = step.done;
    }
    LCHECK(done && ticks == 1 + 101 + 401 + 101);
    LCHECK(rebuilt == std::vector<int>({0, 1, 2, 3, 4, 5, 6, 7, 8, 9}));
    LCHECK(beams == std::vector<int>({-1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, -1}));
}

void testRespawnAnchor() {
    // RespawnAnchorBlock.use: glowstone charges to four; empty it does nothing; charged it sets the spawn in the Nether only.
    LCHECK(respawnAnchorUse(0, true, true) == AnchorUse::Charge);
    LCHECK(respawnAnchorUse(3, true, false) == AnchorUse::Charge);
    LCHECK(respawnAnchorUse(4, true, true) == AnchorUse::SetSpawn);
    LCHECK(respawnAnchorUse(0, false, true) == AnchorUse::Pass);
    LCHECK(respawnAnchorUse(1, false, true) == AnchorUse::SetSpawn);
    LCHECK(respawnAnchorUse(1, false, false) == AnchorUse::Explode);
}

void testVaultKeys() {
    // VaultBlockEntity.tryInsertKey: each kind takes its own key, and rewards a player once.
    LCHECK(vaultUse("", false, false) == VaultUse::Pass);
    LCHECK(vaultUse("trial_key", false, false) == VaultUse::Unlock);
    LCHECK(vaultUse("trial_key", true, false) == VaultUse::WrongKey);
    LCHECK(vaultUse("ominous_trial_key", true, false) == VaultUse::Unlock);
    LCHECK(vaultUse("stone", false, false) == VaultUse::WrongKey);
    LCHECK(vaultUse("trial_key", false, true) == VaultUse::Rewarded);
    LCHECK(vaultUse("stick", true, false, "stick") == VaultUse::Unlock && vaultUse("trial_key", false, false, "stick") == VaultUse::WrongKey);  // (its config's key_item)
}

void testAdvancementEvents() {
    // A criterion for a kill of one mob is met by that kill alone; one that also asks how is never met; a biome's is met there.
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "falcon_advancement_events_test";
    std::filesystem::create_directories(dir / "minecraft" / "advancement" / "story");
    std::ofstream(dir / "minecraft" / "advancement" / "story" / "a.json")
        << R"({"display":{},"criteria":{"c":{"trigger":"minecraft:player_killed_entity","conditions":{"entity":{"type":"minecraft:entity_properties","predicate":{"minecraft:entity_type":"minecraft:zombie"}}}}}})";
    std::ofstream(dir / "minecraft" / "advancement" / "story" / "b.json")
        << R"({"display":{},"criteria":{"c":{"trigger":"minecraft:player_killed_entity","conditions":{"killing_blow":{}}}}})";
    std::ofstream(dir / "minecraft" / "advancement" / "story" / "c.json")
        << R"({"display":{},"criteria":{"c":{"trigger":"minecraft:location","conditions":{"player":{"type":"minecraft:entity_properties","predicate":{"minecraft:location":{"biomes":"minecraft:badlands"}}}}}}})";
    const auto tree = AdvancementTree::load(dir);
    std::set<std::string> done;
    AdvancementContext context;
    context.event = "player_killed_entity";
    context.is("entity.entity_type", "minecraft:pig");
    tree->evaluate(done, context, {});
    LCHECK(done.empty());
    context.words.clear();
    context.is("entity.entity_type", "zombie");
    tree->evaluate(done, context, {});
    LCHECK(done.contains("story/a") && !done.contains("story/b") && !done.contains("story/c"));
    context.event = "location";
    context.is("player.location.biomes", "minecraft:badlands");
    tree->evaluate(done, context, {});
    LCHECK(done.contains("story/c") && !done.contains("story/b"));
    std::filesystem::remove_all(dir);
}

void testGatewayRing() {
    // The dragon fight's gateway ring (endGatewayRingPos): 20 spots on a circle of radius 96 at y 75, in the seed's shuffle order;
    // each death takes the list's last, so the 20 deaths of one world take 20 different spots.
    std::vector<std::array<int, 3>> seen;
    for (int used = 1; used <= 20; ++used) {
        const std::array<int, 3> p = endGatewayRingPos(12345, used);
        LCHECK(p[1] == 75);
        const double d = std::sqrt(static_cast<double>(p[0]) * p[0] + static_cast<double>(p[2]) * p[2]);
        LCHECK(d > 94.0 && d < 98.0);  // (the floor of a circle of radius 96)
        for (const std::array<int, 3>& s : seen) LCHECK(!(s == p));
        seen.push_back(p);
    }
    LCHECK(seen.size() == 20);
    LCHECK(endGatewayRingPos(12345, 1) == endGatewayRingPos(12345, 1));  // the same seed gives the same ring
    bool differs = false;
    for (int used = 1; used <= 20 && !differs; ++used) differs = endGatewayRingPos(54321, used) != endGatewayRingPos(12345, used);
    LCHECK(differs);  // another seed, another order
}
