# Data packs

What a data pack changes in Firecrest (0.27.0, 2026-12-28). A pack is a folder or a `.zip`. Firecrest Builder's Data packs tab puts one on the console's card, for new
worlds or for one that is there. By hand: `falcon/game/datapacks` on the card (`3ds/falcon/game/datapacks` on a 3DS's), then Create World > More Options > Data
Packs; or the world's own `datapacks` folder. The game's log names what it could not read ("a data pack's feature this build cannot make: ...").

| Part | Works | Does not |
|---|---|---|
| Recipes, loot tables, tags, advancements, functions | yes | functions nest 16 deep on the Wii |
| Biomes, terrain, caves, surface rules, features | yes, from y -64 to 320 | what a taller world has outside of that; an `upscale` that is not linear; the `matching_biomes` predicate |
| Structures | yes, with their signs, banners, chests and mobs; block names of older versions are understood | `dimension_origin` placement |
| Dimensions and dimension types | noise and flat generators, sky, light, beds, height for portals, natural spawning | other generators, noise settings written inside the dimension's file, respawn points there, more than 13 |
| World types | those in the tag `worldgen/world_preset/normal` | |
| Mobs | wolf, cat, pig, cow, chicken and frog variants (with the pack's resource pack), enchanted gear | the variants' sounds and `model`, other enchantment providers |
| Armour trims, chat types | yes (trims with the pack's resource pack) | |

## Get More Packs

Since 0.38.0 (2026-12-29) the game finds packs itself, on the Wii, the 3DS and the PC: Resource Packs > Get More Packs, and Create World > More Options > Data Packs > Get More
Packs. It lists what Modrinth has for 26.4.1 (or 26.4), searches and sorts it, and fetches the newest file. A resource pack is then chosen, a data pack is
switched on for the world being made; one cannot be added to a world that is there already (Firecrest Builder can do that). `src/packs/pack_store.cpp` asks, `src/game/pack_browser_screen.cpp` shows.

* A file is taken only from the site's own file server, over HTTPS, up to 250 MB, with the SHA-1 the site gives and a `pack.mcmeta` in it. Its name is cleaned first.
* Modrinth only. CurseForge answers only with a key, which its terms give to one developer and forbid to pass on (left out, Ty, 2026-12-29).
* No pictures: they are WebP, which the game cannot read. A tile in the pack's colour stands for them.
* The consoles trust a short list of certificates (`kRoots`, `ports/wii/net_wii.cpp`, both consoles). Modrinth's files need Starfield Root G2, added for this.

## Against the game's own server

Same seed, blocks of finished chunks that are the same as a 26.4.1 server's: Terralith 3.0.0 99.55 %, Amplified Nether 1.3.1 99.71 %, Nullscape 2.0.1
(End) 100 %, Mystcraft's five noise dimensions 99.14 to 99.99 %, New in Town's four 95.62 to 99.84 %. No biome cell differs in any of them.

Most of what is left is the order. The game's features see what the chunks beside theirs hold already, in the order the server happened to make them; since 0.26.0 ours do too
(worlds made with it), in an order that belongs to the place (`runSees`, `include/falcon/world/world_pipeline.hpp`), so that a world does not depend on the way it was walked. Held against the
same worlds with a server's likely order instead (column by column), Terralith goes from 99.55 to 99.68 %, the plain Overworld from 99.38 to 99.53 % (2026-12-28); with that order backwards, to 99.51 and 99.26 %.
Worlds made before 0.26.0 keep the old way: a world stores only what was changed in it, so what it is generated as must not change.

## On the consoles

In the emulators (Dolphin, Azahar), 2026-12-28; real consoles are 25 to 50 % slower (the Wii) and were not tried with packs.

| World | A chunk's terrain | A whole chunk | Notes |
|---|---|---|---|
| Wii, no packs | 70 ms | 207 ms | 60 fps, heap 52 MB |
| Wii, Terralith and Structory | 278 ms | 587 ms | 60 fps, heap 53 MB, no failed allocation |
| Wii, Mystcraft's archipelago | 532 ms | | spawn area ready after 194 s |
| 3DS, Terralith and Structory | | 810 ms | |
| 3DS, Mystcraft's archipelago | 1175 ms | | spawn area ready after 130 s |
| 3DS, Amplified Nether | 394 ms | 1.6 s | 60 fps |

A pack whose terrain asks for many noises at every block (Mystcraft's do, about ten) is slow by nature: the game's own asks once for 4 x 4 x 8 blocks. `runWide`
(`src/worldgen/density.cpp`) leaves out the noises that cannot change a block any more.

Loading a world with nine packs in the test Dolphin (2026-12-28): what is read before the first chunk took 19 s and takes 8 s since 0.32.0, as the game's small files are one
(`files.fcb`, `launcher/README.md`) and a pack's `.zip` is read in larger pieces. A real card gains more: opening a small file on it is far slower than in Dolphin, and a real Wii
had needed 88 s there. The progress bar moves in that time too, and says what is read.

### How a pack is made to run fast (0.33.0, 2026-12-28)

A pack's files are not rewritten: what they say is turned into a faster form in memory as the world opens, and gives the same blocks and the same answers.

* **Terrain** (`src/worldgen/density_cells.cpp`): a pack's noise formula is worked out a row of blocks at a time, and a noise whose range cannot change a block is left out. Surface rules (`material.cpp`)
  ask a 3D noise once for a box where that settles it. Checked with `falcon_bench_chunks --pipeline`: 14 worlds (eight packs and the game's own dimensions) keep every block.
* **Commands** (`src/game/game_commands*.cpp`): a function's line is read once; `data` changes a storage where it is instead of copying it; a line is read only up to its `run` until that is run; messages nobody
  sees are not written. `FALCON_PROFILE_COMMANDS=1` logs the dearest commands every 10 s.

Whole work for a chunk on the PC, one thread, before and now: Terralith 47 and 31 ms, Amplified Nether 41 and 24, Nullscape 36 and 19, Mystcraft's archipelago 100 and 60, New in Town's Tempest 54 and 15;
the plain Overworld stays at about 22. Nine packs in the test Dolphin, the same flight: terrain 308 and 142 ms a chunk, a tick 12 and 8 ms, the slowest 1 % of frames 30.8 and 16.8 ms.
The Wii rows of the table above are from before this. Not measured on a real console.

Memory (0.36.0, 2026-12-29): nine packs with Terralith settle at 53 to 54 MB of heap in the test Dolphin with 9.6 MB unused, where it was 60 MB with 3.6 (170 s of flight, no failed allocation); in Azahar the
peak went from 45.2 to 37.8 MB. A feature holds only what it uses, a function is read from its pack when it is first run and let go of when it is not run any more, the packs' file names share pages, and an archive is open once.
