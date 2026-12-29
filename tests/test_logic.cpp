#include "test_logic.hpp"

#include "falcon/assets/asset_locator.hpp"
#include "falcon/world/block_registry.hpp"
#include "falcon/world/item_registry.hpp"

#include <filesystem>

int g_logicFailures = 0;

int main() {
    std::printf("logic tests\n");
    if (const auto assets = falcon::locateAssets(std::nullopt); assets.location) {  // (the game's items, where they are: what a piece of armour is worth)
        std::string error;
        const auto blocks = falcon::BlockRegistry::makeMinimal();
        if (const auto items = falcon::ItemRegistry::loadFromGameData(assets.location->root.parent_path(), std::filesystem::temp_directory_path() / "falcon_logic_tests_cache", blocks.get(), error)) falcon::installItemRegistry(items);
    }
    testDayCycle();
    testMobPath();
    testMobMovement();
    testMobBreeding();
    testMobSplash();
    testPhantom();
    testLeads();
    testRiding();
    testArrows();
    testCreaking();
    testDragonPerch();
    testDragonStrafe();
    testDragonPoints();
    testDragonDeath();
    testDragonLastFlight();
    testEntityPartFindDeep();
    testDragonBodyChain();
    testAllay();
    testGolems();
    testEndSpikes();
    testExitPortal();
    testGatewayRing();
    testDragonRespawn();
    testRespawnAnchor();
    testVaultKeys();
    testAdvancementEvents();
    testLegacyRandom();
    testHanging();
    testScoreboard();
    testGlintUv();
    testSoulSpeedEfficiency();
    testSwiftSneakSpeed();
    testFrostWalkerCells();
    testMinecarts();
    testPushing();
    testTwoPlayers();
    testMobEffects();
    testHazards();
    testGolemDetails();
    testHorses();
    testVillagerLife();
    testBlockEntityAnims();
    testMapMarkers();
    testMobGaps();
    testMobPoses();
    testLeashDrop();
    testBlockPredictions();
    testServerPacks();
    testServerUse();
    if (g_logicFailures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_logicFailures);
        return 1;
    }
    std::printf("all logic tests passed\n");
    return 0;
}
