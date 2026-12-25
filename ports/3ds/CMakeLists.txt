# Falcon's terrain generator as a 3DS program (main.cpp): a test of speed and of correctness on the ARM11, nothing drawn.
# Phase 0 of docs/3ds-port-requirements.md; ports/wii is the template.
#
#   ports\3ds\make_romfs.ps1      (once: the data it reads)
#   C:\devkitPro\msys2\usr\bin\bash.exe -l ports/3ds/build.sh      -> build-3ds/falcon_3ds_bench.3dsx (and .elf)
#
# It needs the nlohmann/json and stb headers the PC build fetched (build/_deps).
cmake_minimum_required(VERSION 3.20)
project(falcon_3ds_bench CXX C)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(FALCON_JSON_INCLUDE ${ROOT}/build/_deps/nlohmann_json-src/include CACHE PATH "nlohmann/json include folder")
set(FALCON_STB_INCLUDE ${ROOT}/build/_deps/stb_image-src CACHE PATH "stb_image.h folder")

# devkitARM's int32_t is a long; the PC's and the Wii's is an int, and the code counts on it (std::min(someInt, someInt32)). Both are 4 bytes
# and libctru is C, so the headers are told int: no source needs a change. The compiler's own C++ library takes neither type by name.
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-U__INT32_TYPE__;-D__INT32_TYPE__=int;-U__UINT32_TYPE__;-D__UINT32_TYPE__=unsigned int>"
    "$<$<COMPILE_LANGUAGE:CXX>:-U__INT_LEAST32_TYPE__;-D__INT_LEAST32_TYPE__=int;-U__UINT_LEAST32_TYPE__;-D__UINT_LEAST32_TYPE__=unsigned int>")

file(GLOB WORLDGEN_SOURCES ${ROOT}/src/worldgen/*.cpp)
file(GLOB STRUCTURE_SOURCES ${ROOT}/src/world/structure*.cpp)
# (the same engine as ports/wii/CMakeLists.txt, without the mesher and the player, which the test does not use)
add_library(falcon_3ds_engine STATIC
    ${ROOT}/ports/wii/stb_impl.cpp
    ${WORLDGEN_SOURCES}
    ${STRUCTURE_SOURCES}
    ${ROOT}/src/world/block_registry.cpp
    ${ROOT}/src/world/chunk.cpp
    ${ROOT}/src/world/light.cpp
    ${ROOT}/src/world/decoration.cpp
    ${ROOT}/src/world/world_pipeline.cpp
    ${ROOT}/src/world/features.cpp
    ${ROOT}/src/world/nether_decoration.cpp
    ${ROOT}/src/world/block_support.cpp
    ${ROOT}/src/world/block_tags.cpp
    ${ROOT}/src/world/collision_shapes.cpp
    ${ROOT}/src/world/block_containers.cpp
    ${ROOT}/src/assets/nbt.cpp
)
target_include_directories(falcon_3ds_engine PUBLIC ${ROOT}/include ${FALCON_JSON_INCLUDE} ${FALCON_STB_INCLUDE})
# ponytail: in the engine's sources __wii__ only means "a console" (caches a PC made, small caps). The game needs a FALCON_CONSOLE
# macro in its place before it is built for the 3DS (docs/3ds-port-requirements.md).
target_compile_definitions(falcon_3ds_engine PRIVATE __wii__)
target_compile_options(falcon_3ds_engine PUBLIC -ffunction-sections -fdata-sections)
target_compile_options(falcon_3ds_engine PRIVATE -O3 -fno-math-errno -fno-trapping-math)
# Terrain generation is bit-exact with the game's float arithmetic: never fuse a multiply and an add (the PC and the Wii do the same).
set_source_files_properties(${WORLDGEN_SOURCES} PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")

add_executable(falcon_3ds_bench main.cpp heaps.cpp thread_exit.cpp)
target_include_directories(falcon_3ds_bench PRIVATE ${ROOT}/tools)
target_link_libraries(falcon_3ds_bench PRIVATE falcon_3ds_engine)
target_link_options(falcon_3ds_bench PRIVATE -Wl,--gc-sections)
ctr_generate_smdh(OUTPUT falcon_3ds_bench.smdh NAME "Firecrest chunk test" DESCRIPTION "Times the terrain generator" AUTHOR "Firecrest, based on Falcon")
ctr_create_3dsx(falcon_3ds_bench SMDH falcon_3ds_bench.smdh ROMFS ${ROOT}/build-3ds/romfs)
