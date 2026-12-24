# Falcon against a reference build (26.3): start-up and memory

Measured on 15 November 2026 on one PC: AMD Ryzen 5 5600G, AMD Radeon RX 580 2048SP, 16 GB RAM, Windows 10, Java 25. The scripts are in `tools/vs_reference`.
**No frame rate comparison with the reference client was run.** What follows is the start-up time and the memory of the two programs in the same world, nothing else.

## Results

| | Time from starting the process to "in the world" | Working set 30 s later | Private memory 30 s later |
| --- | --- | --- | --- |
| The reference client 26.3, render distance 8 | 15.2 s, 15.6 s | 1484 MB | 2296 MB |
| Falcon, first start (caches are built), render distance 8 | 9.2 s, 9.2 s, 9.1 s | 245 MB | 370 MB |
| Falcon, later starts, render distance 8 | 5.3 s | 245 MB | 373 MB |
| Falcon, later starts, render distance 16 | 5.3 s | 392 MB | 521 MB |

The reference client's memory is from one run, its start-up time from two (the second came from a probe run of the same kind); the reference client at render distance 16 was not measured. Falcon's first-start
figures are three runs and its memory at render distance 8 three runs (244.6, 245.7 and 244.8 MB). The raw numbers of the runs are in `docs/benchmarks/vs-reference.json`.

## Method

* **The same world.** Both games open a world with the seed 8676910650601010077 that has no chunks yet, so both generate the terrain. The reference client 26.3 keeps a world's generation settings in
  `data/<namespace>/world_gen_settings.dat` and ignores the seed in a `level.dat` made by Falcon, so `make_world.ps1` takes a settings file that the reference client itself made and changes only its
  seed to Falcon's.
* **The same options** (`tools/vs_reference/common.ps1`, `Write-BenchOptions`): render distance 8 (or 16) and the same simulation distance, vsync off, frame cap off, clouds off, minimal
  particles, no entity shadows, window 854x480, no pausing when the window loses focus.
* **The reference client** is started the way the official launcher starts it, from a third-party launcher's local copy of the game on this PC: a 2 GB heap (the official launcher's default limit) with
  the default garbage collector, `--quickPlaySingleplayer`. A made-up access token is used, and the addresses of the platform vendor's profile services are pointed at a closed port so that they fail
  at once; with the made-up token they answered slowly (401, 429), which would have been measured as start-up time.
* **Falcon** is `Falcon.exe` of the 1.2.0 build, with its tables and the game's own `data/` laid out as the launcher lays them out. The player stands where the reference client's player spawned
  (`--cam 9.5,63,1.5,0,0`), so the player does not move and no ticks are run for them.
* **"In the world".** The reference client: the moment its log says `... logged in with entity id`, which is a moment before the first picture of the world (it favours the reference client slightly). Falcon: the
  moment it says `spawn area loaded` (its loading screen waits for the chunks around the spawn). Both are timed by a stopwatch from the start of the process, polling the log file.
* **Memory** is read with `Process.WorkingSet64` and `PrivateMemorySize64` 30 seconds after that moment.
* **Windows.** The reference client ran in a visible window. Falcon ran in a hidden, unfocused one (`--background`), so that nothing was shown on the screen. The start-up time and the memory do
  not depend much on that; a frame rate would.

## What this does not show

* These runs are older than 2026-11-26, when Falcon started generating the game's structures and every feature of the world (about 3x the old cost per chunk on a first load). The reference
  client also runs the server tick, mobs and particles, which Falcon's singleplayer has less of, so a part of the difference is work Falcon does not do.
* Few runs on one PC. They show the size of the difference, not exact figures.
* The "first start" of the reference client was not measured separately: its game folder was new each time, but the PC had run it before and its files were in the file cache.

## Repeating it

```
tools\vs_reference\make_world.ps1                         # the two worlds with one seed (needs a world_gen_settings.dat that the reference client made, see the script)
tools\vs_reference\run_reference.ps1 -RenderDistance 8       # a VISIBLE reference-client window for about a minute
tools\vs_reference\run_falcon.ps1 -RenderDistance 8 -Hidden          # first start: caches are built
tools\vs_reference\run_falcon.ps1 -RenderDistance 8 -Hidden -Warm    # later starts (after a run of the same -Name)
```

`run_reference.ps1` brings the game window to the front for a moment to give it a key press (the game reads keys only while it has the focus) and only ever looks at the game's own
screenshots; nothing of the desktop is captured.
