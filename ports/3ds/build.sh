#!/bin/bash
# Builds ports/3ds into build-3ds/ with devkitPro's own MSYS2 shell:
#   C:\devkitPro\msys2\usr\bin\bash.exe -l ports/3ds/build.sh      (from the repository root)
set -e
export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM
cd "$(dirname "$0")/../.."
cmake -S ports/3ds -B build-3ds -G "Unix Makefiles" -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/3DS.cmake" -DCMAKE_BUILD_TYPE=Release
cmake --build build-3ds -j 8
