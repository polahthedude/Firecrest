# Falcon's terrain generator as a Wii program (main.cpp): a test of speed and of correctness on the Wii's CPU, nothing drawn.
#
#   cmake -S ports/wii -B build-wii -G Ninja -DCMAKE_TOOLCHAIN_FILE=C:/devkitPro/cmake/Wii.cmake
#   cmake --build build-wii          -> build-wii/falcon_wii_bench.dol (and .elf)
#
# It needs the nlohmann/json headers the PC build fetched (build/_deps), or FALCON_JSON_INCLUDE pointing at them.
cmake_minimum_required(VERSION 3.20)
project(falcon_wii_bench CXX C)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(FALCON_JSON_INCLUDE ${ROOT}/build/_deps/nlohmann_json-src/include CACHE PATH "nlohmann/json include folder")
set(FALCON_STB_INCLUDE ${ROOT}/build/_deps/stb_image-src CACHE PATH "stb_image.h folder")

file(GLOB WORLDGEN_SOURCES ${ROOT}/src/worldgen/*.cpp)
# The engine code both programs share, compiled once.
add_library(falcon_wii_engine STATIC
    atomic_shim.c
    stb_impl.cpp
    ${WORLDGEN_SOURCES}
    ${ROOT}/src/world/block_registry.cpp
    ${ROOT}/src/world/chunk.cpp
    ${ROOT}/src/world/light.cpp
    ${ROOT}/src/world/decoration.cpp
    ${ROOT}/src/world/mesher.cpp
    # The game's decoration and structures (world/world_pipeline.hpp)
    ${ROOT}/src/world/world_pipeline.cpp
    ${ROOT}/src/world/features.cpp
    ${ROOT}/src/world/java_hash_set.cpp
    ${ROOT}/src/world/structures.cpp
    ${ROOT}/src/world/structure_end_city.cpp
    ${ROOT}/src/world/structure_fortress.cpp
    ${ROOT}/src/world/structure_jigsaw.cpp
    ${ROOT}/src/world/structure_mansion.cpp
    ${ROOT}/src/world/structure_monument.cpp
    ${ROOT}/src/world/structure_stronghold.cpp
    ${ROOT}/src/world/structure_templates.cpp
    ${ROOT}/src/world/structure_temples.cpp
    ${ROOT}/src/world/nether_decoration.cpp
    ${ROOT}/src/world/block_support.cpp
    ${ROOT}/src/world/portal_shape.cpp
    ${ROOT}/src/world/block_tags.cpp
    ${ROOT}/src/world/collision_shapes.cpp
    # The player's body and physics (the viewer walks with it)
    ${ROOT}/src/world/player.cpp
    ${ROOT}/src/world/player_movement.cpp
    ${ROOT}/src/world/fluids.cpp  # (the water current that pushes the player)
    ${ROOT}/src/assets/nbt.cpp
)
target_include_directories(falcon_wii_engine PUBLIC ${ROOT}/include ${FALCON_JSON_INCLUDE} ${FALCON_STB_INCLUDE})
# Every function and datum in a section of its own, so the linker can leave out what nothing uses (--gc-sections below).
target_compile_options(falcon_wii_engine PUBLIC -ffunction-sections -fdata-sections)
# The engine (generation, light, meshing: the Wii's slowest work) for speed; the rest of the game is compiled for size (below).
# (No math library call sets errno or traps for anyone here: floor, sqrt and choices between floats need no call or branch. The results are the same bits.)
target_compile_options(falcon_wii_engine PRIVATE -O3 -fno-math-errno -fno-trapping-math)
# (libogc sets up no thread-local storage: the engine's per-thread scratch goes through FALCON_THREAD_LOCAL, util/thread_local.hpp.)
# Terrain generation is bit-exact with the game's float arithmetic: never fuse a multiply and an add (the PC build does the same).
set_source_files_properties(${WORLDGEN_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
target_link_libraries(falcon_wii_engine PUBLIC fat)
# The engine is compiled knowing which way its branches go: profile/<source>.gcda, recorded in the test Dolphin (ports/wii/README.md). A source changed since
# only loses what no longer fits; record again after big changes. RECORD: the build that records; OFF: neither.
set(FALCON_WII_PROFILE USE CACHE STRING "the chunk engine's profile: USE, RECORD or OFF")
get_target_property(PROFILED_SOURCES falcon_wii_engine SOURCES)
foreach(source ${PROFILED_SOURCES})
    get_filename_component(name ${source} NAME_WE)
    set(profile ${CMAKE_CURRENT_SOURCE_DIR}/profile/${name}.gcda)
    if(FALCON_WII_PROFILE STREQUAL "RECORD")
        set_property(SOURCE ${source} APPEND PROPERTY COMPILE_OPTIONS -fprofile-generate -fprofile-update=single -fprofile-info-section=gcov_info)
    elseif(FALCON_WII_PROFILE STREQUAL "USE" AND EXISTS ${profile})
        # (the compiler looks for it beside the object file)
        cmake_path(REMOVE_EXTENSION source LAST_ONLY OUTPUT_VARIABLE object)
        cmake_path(NORMAL_PATH object)
        string(REGEX REPLACE "^/" "" object ${object})
        set(beside ${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/falcon_wii_engine.dir/${object}.gcda)
        configure_file(${profile} ${beside} COPYONLY)
        # (what the recording never ran is made small, not fast; -correction: a recording an edit no longer fits is smoothed, not an error)
        set_property(SOURCE ${source} APPEND PROPERTY COMPILE_OPTIONS -fprofile-use -fprofile-correction -Wmissing-profile -Wno-coverage-mismatch)
        set_property(SOURCE ${source} APPEND PROPERTY OBJECT_DEPENDS ${beside})
    endif()
endforeach()

# The terrain test (main.cpp) and the GX terrain viewer (viewer.cpp).
# libogc's SD driver reads the card's high-speed answer (64 bytes) into a static buffer aligned to 32. When the link put it across
# a 4 KB boundary, the real Wii never answered and start-up hung on a black screen (2026-12-22; Dolphin does not show it). Aligned to
# its own size it cannot cross one, so the programs link their own copy of that object.
find_library(FALCON_LIBOGC ogc PATHS $ENV{DEVKITPRO}/libogc/lib/wii /opt/devkitpro/libogc/lib/wii NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
set(WIISD_OBJ ${CMAKE_CURRENT_BINARY_DIR}/wiisd_aligned/wiisd.o)
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/wiisd_aligned)
add_custom_command(OUTPUT ${WIISD_OBJ}
    COMMAND ${CMAKE_AR} x ${FALCON_LIBOGC} wiisd.o
    COMMAND ${CMAKE_OBJCOPY} --set-section-alignment .bss.__sd0_functions=64 wiisd.o
    DEPENDS ${FALCON_LIBOGC} WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/wiisd_aligned VERBATIM)
set_source_files_properties(${WIISD_OBJ} PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_executable(falcon_wii_bench main.cpp ${ROOT}/src/world/block_containers.cpp ${ROOT}/src/assets/snbt.cpp ${WIISD_OBJ})
target_link_libraries(falcon_wii_bench PRIVATE falcon_wii_engine)
ogc_create_dol(falcon_wii_bench)
add_executable(falcon_wii_viewer viewer.cpp models.cpp ${WIISD_OBJ})
target_link_libraries(falcon_wii_viewer PRIVATE falcon_wii_engine)
ogc_create_dol(falcon_wii_viewer)

# The whole game (ports/wii/game.cpp): every source of the PC game but the ones the Wii has its own of (platform_wii.cpp: the window,
# OpenGL, the clipboard, key names; crypto_wii.cpp and net_wii.cpp: mbedTLS for the ciphers and HTTPS, no dialogs) and the Vulkan backend. shim/ stands in for the Linux headers it lacks. Phase 1 of the port: the game runs, nothing is drawn yet.
file(GLOB_RECURSE GAME_SOURCES CONFIGURE_DEPENDS ${ROOT}/src/*.cpp ${ROOT}/src/*.c)
list(FILTER GAME_SOURCES EXCLUDE REGEX "/src/(vulkan/|main\.cpp|gfx/gl\.cpp|platform/(window|clipboard|key_names|dialog)\.cpp)")
get_target_property(ENGINE_SOURCES falcon_wii_engine SOURCES)
list(REMOVE_ITEM GAME_SOURCES ${ENGINE_SOURCES})
add_executable(falcon_wii_game game.cpp memset.cpp platform_wii.cpp gx_gl.cpp crypto_wii.cpp net_wii.cpp ${WIISD_OBJ} ${GAME_SOURCES})
target_include_directories(falcon_wii_game PRIVATE shim ${ROOT}/build/generated ${ROOT}/build/_deps/glfw-src/include
    ${ROOT}/build/_deps/stb_vorbis-src ${ROOT}/build/_deps/stb_image_write-src)
target_compile_definitions(falcon_wii_game PRIVATE GLFW_INCLUDE_NONE STBI_NO_THREAD_LOCALS)  # (miniaudio.h: shim/miniaudio.h, the Wii's audio interface)
target_link_options(falcon_wii_game PRIVATE -Wl,--wrap=memset -Wl,--wrap=sqrt -Wl,--wrap=sqrtf -Wl,--wrap=__syscall_thread_create -Wl,--wrap=__cxa_throw -Wl,--wrap=_read_r -Wl,--wrap=_write_r -Wl,--wrap=_close_r -Wl,--wrap=wiiuse_write_data -Wl,--wrap=wiiuse_io_write -Wl,--wrap=wiiuse_rumble -Wl,--wrap=parse_event -Wl,--wrap=motion_plus_event -Wl,--wrap=BTE_SetConnectionRequestCallback -Wl,--wrap=BTE_SetLinkKeyRequestCallback -Wl,--wrap=BTE_SetLinkKeyNotificationCallback -Wl,--wrap=BTE_SetDisconnectCallback -Wl,--wrap=BTE_LinkKeyRequestNegativeReply -Wl,--wrap=CONF_GetPadDevices -Wl,--wrap=CONF_SetPadDevices -Wl,--wrap=wiiuse_init_cmd_queue)  # (platform_wii.cpp: game threads below the main thread; game.cpp: every throw logged)
# -Os: the program sits in MEM1 (24 MB) and what it takes there is heap the game does not get.
target_compile_options(falcon_wii_game PRIVATE -Os -include ${CMAKE_CURRENT_SOURCE_DIR}/shim/wii_compat.h)
# (what every frame runs, and what it hands the GPU, for speed: 100 KB or so)
set_source_files_properties(gx_gl.cpp ${ROOT}/src/render/world_renderer.cpp ${ROOT}/src/render/world_renderer_draw.cpp PROPERTIES COMPILE_OPTIONS "-O2")
target_link_options(falcon_wii_game PRIVATE -Wl,--gc-sections)
# TLS and the ciphers of online mode: mbedTLS 3.6 (the release's source, unpacked here; devkitPro has no Wii package of it).
set(FALCON_MBEDTLS_DIR ${ROOT}/build-wii/third_party/mbedtls-3.6.8 CACHE PATH "mbedTLS 3.6 source folder")
file(GLOB MBEDTLS_SOURCES ${FALCON_MBEDTLS_DIR}/library/*.c)
add_library(falcon_wii_mbedtls STATIC ${MBEDTLS_SOURCES})
target_include_directories(falcon_wii_mbedtls PUBLIC ${FALCON_MBEDTLS_DIR}/include PRIVATE ${FALCON_MBEDTLS_DIR}/library)
target_compile_definitions(falcon_wii_mbedtls PUBLIC MBEDTLS_USER_CONFIG_FILE="${CMAKE_CURRENT_SOURCE_DIR}/mbedtls_wii_config.h")
get_filename_component(MBEDTLS_REAL "${FALCON_MBEDTLS_DIR}" REALPATH)  # (its messages name its files: not with the builder's own folders)
target_compile_options(falcon_wii_mbedtls PRIVATE -Os -ffunction-sections -fdata-sections "-ffile-prefix-map=${FALCON_MBEDTLS_DIR}=mbedtls" "-ffile-prefix-map=${MBEDTLS_REAL}=mbedtls")
target_link_libraries(falcon_wii_game PRIVATE falcon_wii_engine falcon_wii_mbedtls wiiuse bte)
option(FALCON_WII_HEAP_TRACE "live heap by caller in game.txt every 30 s (heap_trace.cpp)" OFF)
option(FALCON_WII_POOL "section-sized blocks from a region of their own (pool.cpp); not with the heap trace" ON)
if(FALCON_WII_POOL AND NOT FALCON_WII_HEAP_TRACE)
    target_sources(falcon_wii_game PRIVATE pool.cpp)
    set_source_files_properties(game.cpp PROPERTIES COMPILE_DEFINITIONS FALCON_WII_POOL=1)  # (as below)
endif()
if(FALCON_WII_HEAP_TRACE)
    target_sources(falcon_wii_game PRIVATE heap_trace.cpp)
    target_link_options(falcon_wii_game PRIVATE -Wl,--wrap=malloc -Wl,--wrap=free -Wl,--wrap=calloc -Wl,--wrap=realloc -Wl,--wrap=memalign)
    set_source_files_properties(game.cpp PROPERTIES COMPILE_DEFINITIONS FALCON_WII_HEAP_TRACE)  # (game.cpp only: the rest need no rebuild)
endif()
if(FALCON_WII_PROFILE STREQUAL "RECORD")
    target_sources(falcon_wii_game PRIVATE gcov_dump.cpp)
    set_property(SOURCE game.cpp APPEND PROPERTY COMPILE_DEFINITIONS FALCON_WII_RECORD)
    target_link_libraries(falcon_wii_game PRIVATE gcov)
endif()
# (a plain thread_local reads and writes over other data here, and the game crashes minutes later: use FALCON_THREAD_LOCAL. The link fails instead)
add_custom_command(TARGET falcon_wii_game POST_BUILD
    COMMAND ${CMAKE_COMMAND} -DREADELF=${CMAKE_READELF} -DELF=$<TARGET_FILE:falcon_wii_game> -P ${CMAKE_CURRENT_SOURCE_DIR}/no_thread_local.cmake)
ogc_create_dol(falcon_wii_game)

# The Wii Menu channel's program (make_wad.py): starts the game's boot.dol from the SD card, so it sits above where that loads.
add_executable(falcon_wii_forwarder forwarder.c ${WIISD_OBJ})
target_link_libraries(falcon_wii_forwarder PRIVATE fat)
target_link_options(falcon_wii_forwarder PRIVATE -Wl,--section-start,.init=0x81200000)
ogc_create_dol(falcon_wii_forwarder)
