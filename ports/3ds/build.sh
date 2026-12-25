#!/bin/bash
# Builds ports/3ds into build-3ds/ with devkitPro's own MSYS2 shell:
#   C:\devkitPro\msys2\usr\bin\bash.exe -l ports/3ds/build.sh [falcon_3ds_game | falcon_3ds_bench]      (from the repository root; both without a name)
# In a worktree, FALCON_PC_BUILD=<the main folder's build, as /c/...> says where the PC build's fetched headers are.
set -e
export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM
cd "$(dirname "$0")/../.."
cmake -S ports/3ds -B build-3ds -G "Unix Makefiles" -DCMAKE_TOOLCHAIN_FILE="$DEVKITPRO/cmake/3DS.cmake" -DCMAKE_BUILD_TYPE=Release ${FALCON_PC_BUILD:+-DFALCON_PC_BUILD="$FALCON_PC_BUILD"}
cmake --build build-3ds -j 8 ${1:+--target "${1}_3dsx"}
