# Worlds between the game and Firecrest (26.4.1)

State 0.36.0 (2026-12-29): a save folder of the game opens, is played, and is written back in the game's own form when it is left, on PC, Wii and
New 3DS. A world of an older version is upgraded first. Worlds that began in Firecrest cannot go to the game yet. Tried with the 26.4.1 server, not
with the game's own client.

## How it works

* **Playing** (`src/world/game_world.cpp`): finished chunks come from the region files, the rest from the seed. Changes stay in `falcon_save.dat` (and
  `_nether`, `_end`) beside them until the world is left. Mobs, dropped items, paintings, item frames and maps come from the entity and map files
  (`game_entities.cpp`).
* **Writing back** (`game_export.cpp`): when the world is left, the changed chunks, chests, mobs, the player, maps, rules, time, weather, border and dragon
  fight go into the game's files; what Firecrest does not know (a block, an item, a mob's field) stays as it was. A chunk is written to free sectors first
  and its table entry last. `falcon_exchange.dat` notes what was written, so that only what changed since is written again. Measured on PC: 57 to 113 ms
  for 4 to 52 chunks.
* **The game has played it since:** `level.dat` is then newer than the note, so the game's files count and Firecrest's old save is kept as `*.before`.
* **If the console is switched off before the world is left**, the changes are still in `falcon_save.dat` and are written the next time it is left.

## Older worlds

The world list asks, then `upgradeGameFolder` (`old_worlds.cpp`) moves the folders and writes `level.dat` last, so that a run that was cut off goes on the
next time. The old `level.dat` stays as `level.dat_before`; the older version cannot open the folder afterwards. A chunk, its chests and its mobs
are upgraded when they are read and written in the new form when they change (the game upgrades the rest itself).

| World of | What is done |
|---|---|
| 1.18 to 26.3 | Renamed blocks and items, item components, moved folders, parts of `level.dat` |
| 1.16 and 1.17 | Chunks under `Level`; the ground below 0 is this version's, and the old bedrock floor becomes deepslate |
| 1.13 to 1.15 | Block states across longs, biomes by number, walls, dust and jigsaws in their old form |
| 1.2 to 1.12 | Numbered blocks and items (`old_blocks.cpp`), and joining what was not saved: fences, panes, walls, stairs, doors, chests, dust, snow on grass |

Checked against the 26.4.1 server's own upgrade with `falcon_upgrade_probe` (2026-12-29), on test worlds made by hand: 1.14.4, 1.16.5 and 1.17.1 blocks
are all the same; in 1.12.2 what differs is what the game breaks off for want of a support, and power in dust. 5488 items of 1.12 come out the
same but for 50 with numbers that never were. **No world saved by an old version itself was there to try.**

Left out: structures' own records (a monument's or hut's special mobs do not come back in an upgraded chunk), villagers' memories, custom biomes by
number, blending old ground into new at the border (the game smooths it), unfinished chunks (they are generated).

## Limits

* New ground in an exported chunk has no structure record. Ridden mounts and parrots on a shoulder are put beside the player. A coloured name that is
  changed loses its colours.
* "Generate structures: off" is ignored for new land.
* Refused with the reason: a newer version than 26.4.1, LZ4 or custom region compression, dimensions made in a way Firecrest does not know.
* Bedrock and console editions' worlds: not read.

## What was proven (small worlds, PC)

* **Import** (`import`): the server's platform, sign text, chest (enchanted, renamed, damaged sword), barrel with a written book, the player's
  inventory, armour, off hand, ender chest and level opened in Firecrest. This used the edits form, which is fine for showing the mapping.
* **Back into the game's chunks** (`patch`): the imported world was played, a diamond block placed and saved; 118 blocks in 32 chunks went
  back (the block, the rest water and plants that moved while playing). The server showed the diamond block, chests, furnace and book
  unchanged, the named cow where it was, and the entity files byte for byte the same. Patching again changed 0 blocks. Blocks only: a changed
  chest or sign is not merged yet.
* **A Firecrest world into the game** (`export`): 142 changed chunks written, the rest left to the server. It opened with no load errors;
  stairs' state, stone, glass, a hole of air and a lone block far away tested right, the chest's sword kept name, damage and enchantment, the
  sign its text, the cow its place, the player inventory, armour, level, ender chest and position, and the clock the time of day.
* **Heightmaps and light** can be left out: the game makes both, and rechecks its points of interest against the blocks on load.

### Seams

Chunks the game generates beside an exported chunk are not quite what they would have been. Compared with a run of the game alone, on the
same 183 neighbouring chunks: 1,142 blocks differ a chunk, against 335 between two runs of the game (chunks further off: 206 against 208).
The game never runs the features that start in a chunk it did not make, so their part across the border is missing: mostly underground
stone, ore and clay blobs, cut flat at the chunk edge. Imported worlds do not have this where the game had already made the chunks. A world
made in Firecrest has it at the edge of what was exported. Writing every explored square (`inhabited_`), not only changed chunks, would
move that edge away from where the player built.

## The two formats, item by item

Written 2026-12-28 before the work, for a world that begins in Firecrest. For a world of the game nothing marked "lost" is lost: it stays in the game's files.

| What | Game (26.4.1) | Firecrest | Status | What the player notices |
|---|---|---|---|---|
| Seed, world type | `data/minecraft/world_gen_settings.dat` | `level.dat` WorldGenSettings | Both (proven for Default) | Other world types need their generator settings written; data packs' dimensions not handled |
| Name, mode, difficulty, hardcore, cheats, last played | `level.dat` | `level.dat`, save | Both | Nothing |
| World spawn | `level.dat` spawn | `falcon_spawn.txt` | Both (written by the probe, not tested in the game) | Spawn may move if not written |
| Game rules | `data/minecraft/game_rules.dat` | save | Both, by name | Rules Firecrest lacks stay in the game's file |
| Time of day, game time | `world_clocks.dat`, `level.dat` Time | save | Both (time of day proven) | |
| Weather | `data/minecraft/weather.dat` | save | Both | |
| World border | per dimension `data/minecraft/world_border.dat` | save (one) | Both for the Overworld | Borders of Nether and End are one in Firecrest |
| Scoreboard, teams, boss bars, command storage, stopwatches, random sequences | `data/minecraft/*.dat` | save | Both, needs mapping | |
| Wandering trader | `wandering_trader.dat` | save | Both | |
| Raid | per dimension `raids.dat` | save | One way at best | A raid under way is lost |
| Scheduled events and block ticks, fluid ticks | `scheduled_events.dat`, chunks | not saved | Lost | Running redstone clocks and flowing water may stop until touched |
| Forced chunks | `chunk_tickets.dat` | not checked | Kept in the game | |
| Ender dragon fight, gateways | `the_end/.../ender_dragon_fight.dat` | save | Both, needs mapping | |
| Maps | `data/minecraft/maps/<n>.dat`, `last_id.dat` | save | Both, needs mapping | |
| Blocks and states | `region/*.mca` | edits | Both (proven) | |
| Biomes | chunk, one per block since 26.4 | per 4 x 4 x 4 (only `/fillbiome`) | Game's kept; export makes them from the seed | `/fillbiome` lost on export |
| Light, heightmaps | chunk | not saved | Made up again | Nothing |
| Structures (where they are) | chunk `structures` | made from the seed | Lost in chunks written from scratch | A rewritten monument or hut chunk would stop spawning its mobs: the export must write these |
| Points of interest | `poi/*.mca` | none | Made up again from blocks | Villagers' claimed beds and jobs may be re-taken |
| Containers, signs, banners, spawners, other block entities | chunk `block_entities` | save containers | Both for chests and signs (proven); each other kind needs its mapping | |
| Unopened loot chests | `LootTable` in the block entity | filled when generated | Export writes the items | Loot is fixed at export instead of at first opening |
| Item components | structured | text | Both for what was tried (name, damage, enchantments, book) | All components not tried |
| Items and blocks Firecrest does not know | anywhere | skipped | Kept in the game | Invisible in Firecrest; a container holding one must be merged slot by slot or it is lost |
| Mobs, villagers' trades, pets, vehicles | `entities/*.mca` | save `mobs`, own field names | Export proven for kind, place, health, name; import not written | The most work: each field needs a mapping |
| Items on the ground, orbs, paintings, item frames | `entities/*.mca` | save | Both, needs mapping | |
| Arrows and other things in flight | `entities/*.mca` | not checked | Kept in the game | |
| Player: place, look, health, food, xp, inventory, armour, ender chest, game mode | `players/data/<uuid>.dat` | save | Both (proven) | |
| Respawn point, last death, warden warnings, xp seed | player file | save (under `weather`) | Both, needs mapping | |
| Effects, attributes, tags, recipe book | player file | save (attributes partly) | Both, needs mapping | Attribute modifiers may be lost |
| Statistics, advancements | `players/stats`, `players/advancements` (JSON) | save: done ones only | Both with loss | Part-done advancements and dates lost for Firecrest-made worlds |
| Other players | their own files | none | Kept in the game | |
| Data packs | `datapacks/` | `datapacks/` | Copied | |
| `icon.png`, resource pack | world folder | not used | Kept | |

Whose player is it: the game loads `players/data/<singleplayer_uuid>.dat` in single player, `singleplayer_uuid` being in `level.dat`. Export
should set it to the account chosen in the builder; advancements and stats go by the account's own UUID.

## Decisions (Ty, 2026-12-28)

1. **The game's worlds to the Wii and back for the same world first.** Worlds that began in Firecrest come after.
2. **Full compatibility, on the consoles themselves.** No PC program is needed: a world folder of the game copied to the card opens, and the same
   folder copied back to a PC opens in the game.
3. **A world is a plain save folder.** Copying it replaces or stands beside another as the player's file copy does; Firecrest renames and merges nothing.
4. **Older worlds are brought up to 26.4.1 on the consoles**, not refused.

Still to do: a world that began in Firecrest into the game (`level.dat` and `world_gen_settings.dat` for every world type, chunks with structure records), and a
"Worlds" page in the builder.

## Trying it

```
cmake --build build --target falcon_world_exchange
build\tests\falcon_world_exchange measure <game world> [overworld|the_nether|the_end [exported world]]
build\tests\falcon_world_exchange compare <game world> <game world> [exported world]
build\tests\falcon_world_exchange import  <game world> <saves folder> <name>
build\tests\falcon_world_exchange patch   <game world> <firecrest world> <new game world>
build\tests\falcon_world_exchange export  <firecrest world> <new game world> [player uuid]
```

Set `FALCON_ASSETS_DIR` first. It never writes into a world it reads.
