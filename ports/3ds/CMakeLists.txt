# Firecrest on the New 3DS. ports/wii is the template, docs/3ds-port-requirements.md the plan. Two programs:
#   falcon_3ds_game   the whole game (game.cpp)
#   falcon_3ds_bench  the terrain generator alone (main.cpp): a test of speed and of correctness on the ARM11, nothing drawn. It packs the data
#                     it reads into itself: ports\3ds\make_romfs.ps1, once
#
#   C:\devkitPro\msys2\usr\bin\bash.exe -l ports/3ds/build.sh [program]      -> build-3ds/<program>.3dsx (and .elf)
#
# It needs what the PC build fetched and made (build/_deps, build/generated): FALCON_PC_BUILD says where that is (a worktree has none of its own).
cmake_minimum_required(VERSION 3.20)
project(falcon_3ds CXX C)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(FALCON_PC_BUILD ${ROOT}/build CACHE PATH "the PC build's folder")
set(FALCON_JSON_INCLUDE ${FALCON_PC_BUILD}/_deps/nlohmann_json-src/include CACHE PATH "nlohmann/json include folder")
set(FALCON_STB_INCLUDE ${FALCON_PC_BUILD}/_deps/stb_image-src CACHE PATH "stb_image.h folder")

# devkitARM's int32_t is a long; the PC's and the Wii's is an int, and the code counts on it (std::min(someInt, someInt32)). Both are 4 bytes
# and libctru is C, so the headers are told int: no source needs a change. The compiler's own C++ library takes neither type by name.
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-U__INT32_TYPE__;-D__INT32_TYPE__=int;-U__UINT32_TYPE__;-D__UINT32_TYPE__=unsigned int>"
    "$<$<COMPILE_LANGUAGE:CXX>:-U__INT_LEAST32_TYPE__;-D__INT_LEAST32_TYPE__=int;-U__UINT_LEAST32_TYPE__;-D__UINT_LEAST32_TYPE__=unsigned int>")

file(GLOB WORLDGEN_SOURCES ${ROOT}/src/worldgen/*.cpp)
file(GLOB STRUCTURE_SOURCES ${ROOT}/src/world/structure*.cpp)
# (the same engine as ports/wii/CMakeLists.txt)
add_library(falcon_3ds_engine STATIC
    ${ROOT}/ports/wii/stb_impl.cpp
    ${WORLDGEN_SOURCES}
    ${STRUCTURE_SOURCES}
    ${ROOT}/src/world/block_registry.cpp
    ${ROOT}/src/world/chunk.cpp
    ${ROOT}/src/world/light.cpp
    ${ROOT}/src/world/decoration.cpp
    ${ROOT}/src/world/mesher.cpp
    ${ROOT}/src/world/player.cpp
    ${ROOT}/src/world/player_movement.cpp
    ${ROOT}/src/world/fluids.cpp
    ${ROOT}/src/world/world_pipeline.cpp
    ${ROOT}/src/world/features.cpp
    ${ROOT}/src/world/nether_decoration.cpp
    ${ROOT}/src/world/block_support.cpp
    ${ROOT}/src/world/block_tags.cpp
    ${ROOT}/src/world/collision_shapes.cpp
    ${ROOT}/src/assets/nbt.cpp
)
target_include_directories(falcon_3ds_engine PUBLIC ${ROOT}/include ${FALCON_JSON_INCLUDE} ${FALCON_STB_INCLUDE})
target_compile_options(falcon_3ds_engine PUBLIC -ffunction-sections -fdata-sections)
target_compile_options(falcon_3ds_engine PRIVATE -O3 -fno-math-errno -fno-trapping-math)
# Terrain generation is bit-exact with the game's float arithmetic: never fuse a multiply and an add (the PC and the Wii do the same).
set_source_files_properties(${WORLDGEN_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

# (cond_var.cpp in place of libctru's condition variables, which lose wake-ups)
set(COND_VAR_WRAPS -Wl,--wrap=__syscall_cond_signal -Wl,--wrap=__syscall_cond_broadcast -Wl,--wrap=__syscall_cond_wait -Wl,--wrap=__syscall_cond_wait_recursive)

if(IS_DIRECTORY ${ROOT}/build-3ds/romfs)  # (make_romfs.ps1 has run)
    add_executable(falcon_3ds_bench main.cpp heaps.cpp thread_exit.cpp cond_var.cpp ${ROOT}/src/world/block_containers.cpp)
    target_include_directories(falcon_3ds_bench PRIVATE ${ROOT}/tools)
    target_link_libraries(falcon_3ds_bench PRIVATE falcon_3ds_engine)
    target_link_options(falcon_3ds_bench PRIVATE -Wl,--gc-sections ${COND_VAR_WRAPS})
    ctr_generate_smdh(OUTPUT falcon_3ds_bench.smdh NAME "Firecrest chunk test" DESCRIPTION "Times the terrain generator" AUTHOR "Firecrest, based on Falcon")
    ctr_create_3dsx(falcon_3ds_bench SMDH falcon_3ds_bench.smdh ROMFS ${ROOT}/build-3ds/romfs)
endif()

# The whole game: every source of the PC game but the ones a console has its own of (platform_3ds.cpp: the window, OpenGL, the clipboard, key
# names; io/ or its stub: dialogs, HTTPS and ciphers) and the Vulkan backend. shim/ stands in for the Linux headers there are none of.
file(GLOB_RECURSE GAME_SOURCES CONFIGURE_DEPENDS ${ROOT}/src/*.cpp ${ROOT}/src/*.c)
list(FILTER GAME_SOURCES EXCLUDE REGEX "/src/(vulkan/|main\\.cpp|gfx/gl\\.cpp|platform/(window|clipboard|key_names|dialog)\\.cpp)")
get_target_property(ENGINE_SOURCES falcon_3ds_engine SOURCES)
list(REMOVE_ITEM GAME_SOURCES ${ENGINE_SOURCES})
add_executable(falcon_3ds_game game.cpp platform_3ds.cpp receive_data.cpp heaps.cpp thread_exit.cpp cond_var.cpp ${GAME_SOURCES})
# The drawing, and the sound and network: each folder's own .cmake adds its sources and libraries to falcon_3ds_game; without it a stub does nothing.
include(gfx/gfx.cmake OPTIONAL RESULT_VARIABLE FALCON_3DS_GFX)
if(NOT FALCON_3DS_GFX)
    target_sources(falcon_3ds_game PRIVATE stub/gfx_stub.cpp)
endif()
include(io/io.cmake OPTIONAL RESULT_VARIABLE FALCON_3DS_IO)
if(NOT FALCON_3DS_IO)
    target_sources(falcon_3ds_game PRIVATE stub/io_stub.cpp)
    target_include_directories(falcon_3ds_game PRIVATE stub)
endif()
target_include_directories(falcon_3ds_game PRIVATE shim ${FALCON_PC_BUILD}/generated ${FALCON_PC_BUILD}/_deps/glfw-src/include
    ${FALCON_PC_BUILD}/_deps/stb_vorbis-src ${FALCON_PC_BUILD}/_deps/stb_image_write-src)
target_compile_definitions(falcon_3ds_game PRIVATE GLFW_INCLUDE_NONE)
target_compile_options(falcon_3ds_game PRIVATE -O2 -include ${CMAKE_CURRENT_SOURCE_DIR}/shim/compat.h)
target_link_libraries(falcon_3ds_game PRIVATE falcon_3ds_engine)
target_link_options(falcon_3ds_game PRIVATE -Wl,--gc-sections -Wl,--wrap=__syscall_thread_create -Wl,--wrap=__cxa_throw ${COND_VAR_WRAPS})  # (platform_3ds.cpp, game.cpp)
ctr_generate_smdh(OUTPUT falcon_3ds_game.smdh NAME "Firecrest" DESCRIPTION "The game (port in progress)" AUTHOR "Firecrest, based on Falcon" ICON ${CMAKE_CURRENT_SOURCE_DIR}/icon.png)  # (make_icon.py draws it)
ctr_create_3dsx(falcon_3ds_game SMDH falcon_3ds_game.smdh)
