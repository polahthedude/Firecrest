#pragma once

// The tests of the game's rules that need no game data and no graphics card: the clock, the mobs' brains, the portals. Each file has one function that test_logic.cpp calls.
#include <cstdio>

extern int g_logicFailures;

#define LCHECK(expr)                                                                      \
    do {                                                                                  \
        if (!(expr)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #expr); \
            ++g_logicFailures;                                                            \
        }                                                                                 \
    } while (false)

void testDayCycle();
void testMobPath();
void testMobMovement();
void testMobBreeding();
void testMobSplash();
void testPhantom();
void testLeads();
void testRiding();
void testArrows();
void testCreaking();
void testDragonPerch();
void testDragonStrafe();
void testDragonPoints();
void testDragonDeath();
void testDragonLastFlight();
void testEntityPartFindDeep();
void testDragonBodyChain();
void testAllay();
void testGolems();
void testEndSpikes();
void testExitPortal();
void testGatewayRing();
void testDragonRespawn();
void testRespawnAnchor();
void testVaultKeys();
void testAdvancementEvents();
void testLegacyRandom();
void testHanging();
void testScoreboard();
void testGlintUv();
void testSoulSpeedEfficiency();
void testSwiftSneakSpeed();
void testFrostWalkerCells();
void testMinecarts();
void testPushing();       // test_logic_push.cpp
void testTwoPlayers();    // test_logic_push.cpp
void testMobEffects();
void testHazards();
void testGolemDetails();
void testHorses();
void testVillagerLife();
void testBlockEntityAnims();
void testMapMarkers();
void testMobGaps();
void testMobPoses();
void testLeashDrop();
void testBlockPredictions();
void testServerPacks();
void testServerUse();
