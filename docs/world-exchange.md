# Worlds between the game and Firecrest (26.4.1)

A plan, not a feature. Nothing here is in the game yet. Measured 2026-12-28 on PC with `tools/world_exchange.cpp` and the 26.4.1 server
(seed 12345). Not tried on a Wii, a New 3DS or the game's own client.

## Where things stand

* **Game to Firecrest:** a world made by the game can't be opened. Firecrest offers a generated world with the same seed, and saves nothing.
* **Firecrest to game:** does not work at all. The game refuses a Firecrest world ("Overworld settings missing"): 26.4.1 reads the seed and
  dimensions from `data/minecraft/world_gen_settings.dat`, which Firecrest does not write. Writing that file alone would be worse: the world
  would open with none of the player's building in it. It belongs with the export.
* **Both directions can be done, and the key steps are proven** (see "What was proven").

## Recommendation: keep the game's world, play on top of it

An imported world is a copy of the game's own folder, unchanged, with Firecrest's `falcon_save.dat` beside it.

* **Playing:** a chunk that the region files hold finished is read from them. Any other chunk is generated from the seed, as now. Firecrest's
  edits go on top of both, as now.
* **Export:** copy the folder and put only what Firecrest changed into the game's own chunks, entities and player file. Everything Firecrest
  does not understand stays as it was: unknown blocks, block entities, mobs' fields, structure data, maps, other players.
* **Why it is small:** reading a chunk and writing it back from the parsed form gave the same bytes for all 5,201 chunk records tried
  (Overworld and Nether), so patching one loses nothing. Reading a chunk took 0.3 ms on PC, generating one 10.6 ms.

Turning the game's world into Firecrest edits against generated terrain (the obvious way) does not fit the consoles:

| 1,046 finished chunks of a fresh world | |
|---|---|
| Blocks that differ from what Firecrest generates | 562,880 (0.55 %), 538 a chunk, median 253, no chunk identical |
| In `falcon_save.dat` | 4.55 MB (8 bytes a block) |
| In memory, loaded (`WorldEdits` holds everything) | 27.7 MB (50 bytes a block) |
| Only chunks a player has been near (`InhabitedTime` > 0) | still 1,160 a chunk (186 chunks) |

The differences are not player building. They come mostly from the order in which features were placed (lush caves, deep dark, ores), which
the game itself does differently from run to run. The Nether differed by 164 blocks a chunk, the End by none.

Not chosen:

* **Edits only for visited chunks:** fewer chunks, but the same noise in each, and player builds cannot be told from it.
* **Firecrest saves whole chunks in Anvil form for every world:** the cleanest end state, but it replaces the save format and needs chunk
  writing on a slow card. The recommendation can grow into it.
* **Converting in the builder into a chunk format of Firecrest's own:** a second format to keep, and unknown data would be lost.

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

"Both" = can go either way; only what is marked "proven" was tried. With the recommendation, anything "lost" for an imported world is in fact kept in the game's files; it is only
not seen in Firecrest, and a change made to it in the game survives.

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

## What is refused

* A world of a newer version than 26.4.1 (`DataVersion` over 5141). Older ones are brought up, see below.
* LZ4 or custom region compression (methods 4 and 127): only gzip, zlib and none are read. LZ4 is a server setting; refuse with that reason,
  or add an LZ4 reader later.
* Chunks over 1 MiB are kept in `c.x.z.mcc` files: not read yet.
* Worlds whose dimensions use generators Firecrest lacks (some data packs): their finished chunks can be read, new ground cannot be made.
* Bedrock and console editions' worlds.

## Going back and forth

A world is a save folder, copied by the player as between two installs of the game (Ty, 2026-12-28). Whichever copy is put somewhere is the world there:
no merging, no renaming, no marks of who wrote last.

* **Always a whole, valid save:** when a world is left, everything changed is in the game's own files. `falcon_save.dat` beside them is only for a run that was
  cut off. It must be told apart from a leftover: if the game has played the folder since (its `level.dat` is newer than what Firecrest last wrote),
  the game's files count and the old fast save is dropped.
* **No duplicates:** edits are places and states, so applying them twice changes nothing (measured). Mobs and items on the ground keep their UUID
  both ways and are replaced by it.
* **After the writing** the edits are in the region files and leave the fast save, so it does not grow for ever.

## Where it lives for the player

* **Consoles:** the card's `falcon/game/saves/<name>/` holds the game's own folder. It is listed and opened like any other world. The first time, a
  backup is offered and a progress screen shows the work that cannot wait (the player, the rules, an older version's folders).
* **Back to the game:** `falcon_save.dat` stays the fast save while playing. When the world is left, the changed chunks, entities and the player are written into
  the game's own files behind a progress screen, so the folder on the card is always a world the game can open. If power goes, the fast save still
  has everything and the writing starts again: each region file is changed by writing the new chunk to free sectors first and its table entry last.
* **Firecrest Builder (PC):** a "Worlds" page that copies folders to and from the card. A comfort, not needed.
* **PC Firecrest:** the same code.

## Older worlds

The game's own data fixers are hundreds of steps and cannot run here, so Firecrest needs its own, written from what the formats are. A chunk is brought up when
it is first read (on the worker) and written in the new form when it changes; "all of it now" is a choice with a progress screen, needed before the
folder goes back if the game shall not do the rest itself (it can: it upgrades old chunks in the same folder on its own, to be tested with a mix).

| World of | What differs | Size |
|---|---|---|
| 1.18 to 26.3 | Same chunk layout. Renamed blocks and items, item components (1.20.5), moved folders and `level.dat` parts | Medium |
| 1.16 to 1.17 | Chunks under `Level`, 256 blocks high: the ground below 0 has to be made and blended in | Medium to large |
| 1.13 to 1.15 | Block states packed across longs, biomes by number | Small after the one above |
| 1.2 to 1.12 | Numbered blocks and items with data values: a table of about 1,700 states, block entities' extra states (beds, heads, flower pots) | Large |

Order: from the top. Each row opens its worlds by itself; until a row is done, its worlds are refused with the reason.

Time and memory (extrapolated, not measured on a card): a freshly generated world took 24 KB of region files per finished chunk, so 100 MB is
about 4,000 to 10,000 finished chunks and 1 GB ten times that. Import is a file copy: at an assumed 5 MB/s about 20 s and 3.5 minutes, with a
few MB of memory. Export reads and writes only changed chunks (patching 32 chunks took 1 s on PC, mostly start-up). Turning it into edits
instead would have needed about 115 MB of memory for 100 MB of world. The FAT card's limit of 4 GB a file does not matter (a region file is
32 x 32 chunks).

In play on the Wii only loaded chunks are held. A parsed chunk is 50 KB of NBT; `NbtTag`'s tree of it is larger (not measured), so the
reader should stream it, keeping palette, data and block entities only, and must run on the worker, not the main thread.

## Steps

| # | Step | Size | Risk |
|---|---|---|---|
| 1 | A chunk source that reads region files: header, then only the chunk's sectors; blocks, biomes, block entities; on the worker. Falls back to generating. Edits on top as now. All three dimensions | Medium | Wii speed and memory: measure first, on a real card |
| 2 | Open a game world: copy it, make the save (player, time, rules, weather, border), seed block entities into containers as chunks are first read | Medium | Which containers are already taken over must be saved |
| 3 | Mobs and other entities in and out, by UUID, unknown fields kept | Large | The most fields; start with what players care about (pets, villagers, named mobs, item frames, paintings) |
| 4 | Export: patch blocks (done in the probe), block entities and containers slot by slot, player, time, rules | Medium | A wrong merge destroys items: test each block entity kind on the server |
| 5 | Writing back on the console when a world is left: free sectors, table last, the entity files, the player; tried with the power cut at every step | Medium to large | The one step that can harm a world: a backup first |
| 5a | Older worlds, a row of the table above at a time | Medium to large each | Test worlds of each version made by that version's own server |
| 5b | Builder "Worlds" page | Small | |
| 6 | Export a world that began in Firecrest: `level.dat`, `world_gen_settings.dat` for every world type, chunks with structure data and all block entities, explored squares | Medium | Structure data is not serialised today; the seams above |
| 7 | The rest of the table (maps, scoreboard, advancements, stats, dragon fight) | Medium | Low |

Steps 1 and 2 give "bring my world to the Wii". Steps 4 and 5 with blocks, chests and the player give "and take it home again".

## Decisions (Ty, 2026-12-28)

1. **The game's worlds to the Wii and back for the same world first.** Worlds that began in Firecrest come after.
2. **Full compatibility, on the consoles themselves.** No PC program is needed: a world folder of the game copied to the card opens, and the same
   folder copied back to a PC opens in the game.
3. **A world is a plain save folder.** Copying it replaces or stands beside another as the player's file copy does; Firecrest renames and merges nothing.
4. **Older worlds are brought up to 26.4.1 on the consoles**, not refused.

## Not checked

Playing on top of region files (step 1, the heart of the recommendation: no probe reads them while playing). The game's own client opening an exported world (and whether it asks for a backup or warns: it should not, with the same version and only the
three standard dimensions); the Wii and 3DS; big or long-played worlds; villages, trial chambers and other structures' chunks after export;
world types other than Default; the Nether and End for import, patch and export (only measured); multiplayer servers' world folders with many
players.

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
