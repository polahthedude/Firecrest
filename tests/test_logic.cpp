#include "test_logic.hpp"

int g_logicFailures = 0;

int main() {
    std::printf("logic tests\n");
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
    if (g_logicFailures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", g_logicFailures);
        return 1;
    }
    std::printf("all logic tests passed\n");
    return 0;
}
