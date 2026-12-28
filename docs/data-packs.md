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

