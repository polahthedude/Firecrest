# The graphics test

It shows what `c3d_gl.cpp` draws beside what the PC game draws, for the same frame:

1. `build_trace_pc.ps1 -Deps <a filled build\_deps>` builds the PC game in `build-3ds-gfx\dist` with a recorder in place of its OpenGL loader.
2. Run that `Falcon.exe` with `FALCON_GL_TRACE=<file>.trace` set, and `FALCON_NO_MDI=1`, `FALCON_LOW_MEM=1` and `FALCON_CONSOLE_UI=1` as a console has them,
   with `--size 400x240 --graphics-api opengl --capture <file>.png --capture-after <seconds>` and a `--game-dir` of its own. The last frames before the
   picture go into the recording, with all that OpenGL held as they began. Put both files in `build-3ds-gfx\traces`.
3. `C:\devkitPro\msys2\usr\bin\bash.exe -l ports/3ds/gfx/test/build.sh` builds `build-3ds-gfx/3ds/falcon_3ds_gfx.3dsx`.
4. `run_azahar.ps1` plays the recordings in an Azahar of its own and brings back `<file>.bmp` (what `ReadPixels` gives), `<file>.shown.bmp` (what is in the
   screen's memory) and `result.txt` (draws, vertices, memory).

On a console, put the `.trace` files in `sd:/3ds/falcon/gfx/` and start the `.3dsx`; the same files are written there.

A recording and its pictures hold the player's own game data. They stay in `build-3ds-gfx`, which git ignores.
