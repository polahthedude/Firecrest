#!/bin/bash
# Builds ports/wii into build-wii/ with devkitPro's own MSYS2 shell (its CMake toolchain refuses any other CMake):
#   C:\devkitPro\msys2\usr\bin\bash.exe -l ports/wii/build.sh      (from the repository root)
set -e
export DEVKITPRO=/opt/devkitpro DEVKITPPC=/opt/devkitpro/devkitPPC
cd "$(dirname "$0")/../.."
cmake -S ports/wii -B build-wii -G "Unix Makefiles" -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/Wii.cmake" -DCMAKE_BUILD_TYPE=Release
cmake --build build-wii -j 6
