# The graphics on their own: test/replay.cpp plays recordings of the PC game's OpenGL calls through c3d_gl.cpp. See test/README.md.
#
#   C:\devkitPro\msys2\usr\bin\bash.exe -l ports/3ds/gfx/test/build.sh      -> build-3ds-gfx/3ds/falcon_3ds_gfx.3dsx (and .elf)
cmake_minimum_required(VERSION 3.20)
project(falcon_3ds_gfx CXX C ASM)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# (int32_t as int: ports/3ds/CMakeLists.txt says why)
add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:-U__INT32_TYPE__;-D__INT32_TYPE__=int;-U__UINT32_TYPE__;-D__UINT32_TYPE__=unsigned int>"
    "$<$<COMPILE_LANGUAGE:CXX>:-U__INT_LEAST32_TYPE__;-D__INT_LEAST32_TYPE__=int;-U__UINT_LEAST32_TYPE__;-D__UINT_LEAST32_TYPE__=unsigned int>")

add_executable(falcon_3ds_gfx test/replay.cpp ../heaps.cpp)
target_include_directories(falcon_3ds_gfx PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../../include)
target_compile_options(falcon_3ds_gfx PRIVATE -O2 -Wall -Wextra)
set(FALCON_3DS_TARGET falcon_3ds_gfx)
include(gfx.cmake)
ctr_generate_smdh(OUTPUT falcon_3ds_gfx.smdh NAME "Firecrest graphics test" DESCRIPTION "Draws recorded frames" AUTHOR "Firecrest, based on Falcon")
ctr_create_3dsx(falcon_3ds_gfx SMDH falcon_3ds_gfx.smdh)
