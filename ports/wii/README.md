# Firecrest on the Wii

Everything that is only for the Wii is in this folder. The game itself is shared with the PC (`src/`, `include/`), with the Wii's
differences behind `__wii__` and `FALCON_LOW_MEM`. Players don't need any of this: [Firecrest Builder](../../launcher/README.md) makes the
SD card from their own copies of the game.

| | |
|---|---|
| `*.cpp`, `gx_gl.cpp`, `shim/` | the console's side: start, drawing with GX, controllers, network, memory |
| `docs/` | [controls](docs/control-schemes.md) |
| `tools/` | programs run on the PC that bake block models and item icons for the card |
| `tests/`, `test_inputs/` | a test of the memory pool; scripted controllers for Dolphin |
| `profile/` | which way the chunk code's branches go, for the compiler |

## Build

1. Build the PC version once (`cmake --preset release`, `cmake --build --preset release`, see the [main README](../../README.md)). The Wii
   build uses the libraries it downloads into `build/_deps`.
2. Install [devkitPro](https://devkitpro.org) with its Wii tools (devkitPPC, libogc, libfat).
3. Unpack the source of [mbedTLS 3.6.8](https://github.com/Mbed-TLS/mbedtls/releases) to `build-wii/third_party/mbedtls-3.6.8`, or point
   `FALCON_MBEDTLS_DIR` at it.
4. From the repository's root: `C:\devkitPro\msys2\usr\bin\bash.exe -l ports/wii/build.sh`

It gives `build-wii/falcon_wii_game.dol`, which is `sd:/apps/falcon_game/boot.dol` on the card. If msys stops with an `add_item` error, run
it again. The card also needs the game's data from your own copy, which Firecrest Builder puts there.

## The chunk engine's profile (Wii)

The Wii's chunk code (`falcon_wii_engine`) is compiled with a recording of which way its branches go, `ports/wii/profile/*.gcda` (`FALCON_WII_PROFILE`, on by
default): 5 to 9 % less time a chunk and 0.2 MB less program (2026-12-22). The blocks and light it makes are the same bit for bit. An edited source keeps using
what still fits. After big changes to the generator, light or mesher, record again:

1. `cmake -DFALCON_WII_PROFILE=RECORD build-wii` (in devkitPro's shell), build `falcon_wii_game`, and make one trip in the test Dolphin that visits plains, an Ice Caves (`/tp`, needs
   `--cheats`) and the Nether (`FALCON_TEST_NETHER=<seconds>`), until the game ends by itself. Code the trip never runs is compiled for size. It is about half as fast and writes `sd:/falcon/engine.gcov`.
2. `python -I ports/wii/sd_put.py build-wii/dolphin-user/sd.raw get falcon/engine.gcov > engine.gcov`, delete the old `.gcda` files in
   `build-wii/CMakeFiles/falcon_wii_engine.dir` (else the tool merges into them and crashes), then `powerpc-eabi-gcov-tool merge-stream engine.gcov`: that
   writes a `.gcda` beside each object in `build-wii/CMakeFiles/falcon_wii_engine.dir`. Copy them to `ports/wii/profile/<source>.gcda`.
3. `cmake -DFALCON_WII_PROFILE=USE build-wii` and build. Two threads count at once, so the numbers do not quite add up: `-fprofile-correction` allows that.

A `-Wmissing-profile` warning means a recording was not found.
