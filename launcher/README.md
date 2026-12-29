# Firecrest Builder

A Windows program that starts Firecrest on this PC, and makes it for a console from the player's own copy of the game. Those are the Wii and the
New Nintendo 3DS. It replaced the PC launcher on 2026-12-22 (the folder and the CMake targets kept their names).

Its version is the game's (`VERSION` in the top `CMakeLists.txt`).

It needs two things of the player's:

1. **Minecraft: Java Edition 26.4.1, installed on this PC.** It is found by itself (the Minecraft Launcher, Prism, Modrinth, CurseForge, Pandora,
   Horizon), or its `.jar` is chosen. The launcher that installed it checked that the player owns it, so there is no sign-in here, and the
   builder does not download the game for someone who has none. Only sounds that the launcher has not fetched come from Mojang.
2. **The Legacy4J mod's `.jar`** for Minecraft 1.21, dropped on the window. The player downloads it (Modrinth, CurseForge). Without it, menus show
   item icons and use the game's click.

The SD card is found by itself (`src/cards.cpp`): the removable drives are looked at every two seconds, and one that is surely meant is chosen, first
one with Firecrest for the chosen console on it, then one of that console's, then any other in FAT32 that is not the other console's. When two are as likely the player picks. A
folder chosen on a card means the card itself, because the game only works from there. The builder never formats a card.

The Wii Menu's channel goes onto it as `wad/Firecrest.wad`, where WAD managers look; the player installs it once with one, on the console. It needs no
`keys.bin`: a WAD's contents are locked with a title key of our own, and the ticket holds that key locked with the Wii's common key. That one value is
always the same for our title, so the builder carries it (`src/wad.cpp`) and not the common key, which cannot be worked out from it. If Nintendo's
server, which has the public certificates, does not answer, the rest is built without the channel.

It writes a `.zip`, or straight onto an SD card or into a folder: the game for the Homebrew Channel, the game's files, the caches and icons
a PC makes ahead for the Wii, the channel and `README.txt` with the steps. On a card, files that are the same are not
written again, and worlds, options and `args.txt` stay as they are. About 540 MB, 410 MB as a `.zip`, some 26,500 files; a minute or so.

## The New Nintendo 3DS

`n3ds.cpp` puts all the game's data in one file, `3ds/falcon/data.romfs` (`romfs.cpp` writes it, about 480 MB), beside `3ds/Firecrest.3dsx`: three files where the Wii's
card has 26,500. The same Minecraft and Legacy4J files make the same file, and `data.romfs.id` says which one it is. It gets there in one of two ways:

* **On its SD card**, found like the Wii's, or as a `.zip`.
* **Over Wi-Fi** (`hbl.cpp`). The player presses Y in the Homebrew Launcher, which takes the game as from devkitPro's `3dslink` (port 17491), keeps it and starts it with
  `take-data`. The game then waits for its data (port 17493, `ports/3ds/receive_data.cpp`). A sending that broke off goes on where it stopped, and data that is there
  already is not sent again. At 500 KB/s (a New 3DS, 2026-12-24) all of it takes 16 minutes, 8 without the worlds' music.
  * The console is looked for on this PC's own network by trying port 17491 on its 254 addresses, only outwards. `3dslink`'s broadcast finds it too, but listening
    for the answer makes Windows' firewall ask. The player can type the address instead.

An older 3DS has too little memory: the game says so and stops.

## Play

The first tab starts Firecrest on this PC. It needs the installed Minecraft, like a build. The game is inside this program (`falcon_client`) and is written to
`builder\Firecrest.exe`; it reads the unpacked files in `builder\<version>`, where the sounds are copied too (some 400 MB, once). Worlds, settings and
resource packs are in `%LOCALAPPDATA%\Falcon\play`, never in the player's `.minecraft`. There is no sign-in yet, so only singleplayer and servers with
`online-mode=false` work.

The game's 22,000 small files go as one, `falcon/data/files.fcb` (6 MB; `include/falcon/assets/file_bundle.hpp`), since 0.32.0: before a world a console looked for and opened
thousands of them one by one. A build onto a card from before takes the small files off it once the rest is written: those this build has in `files.fcb`, by name,
and folders that are empty then; nothing else. A file the bundle does not have is still read from the card.

## Resource packs, data packs, mods

The Resource packs and Data packs tabs find packs on Modrinth and put them straight on the card (`packs.cpp`). A `.zip` the player has already is put there
the same way: chosen on the tab, or dropped on it. The card is the one chosen in step 4, or one chosen on the tab itself; a game saved as a `.zip` needs the
latter. A Wii's card keeps packs in `falcon/game`, a 3DS's in `3ds/falcon/game`. Mods only say "Coming Soon!".

* **Each pack has its own page**: pictures, facts and the author's text, which is Markdown with HTML in it. The page makes that text anew from a short list of
  plain elements, so nothing in it can run, and shows pictures only from Modrinth, Imgur and GitHub (also held to by the content policy in
  `webview_host.cpp`). Pictures from elsewhere are left out. Links open in the player's browser.

* **Modrinth's API needs no key**, only a program name in the User-Agent, and allows 300 requests a minute. CurseForge's answers "API Key missing or
  invalid" (403, 2026-12-23), so it is not used.
* Only packs for the builder's game version are listed. The newest release is taken and checked against its SHA-1. Downloads stay in `builder\packs\`, with `known.json`: what the packs
  sent before are called.
* **Resource packs** go to `falcon/game/resourcepacks` as a `.zip`. Only those marked 16x or 8x- are listed, and none over 64 MB is sent, for the
  Wii's memory. The player turns them on in the game. One sent this way (Default Dark Mode)
  was found and put on in the test Dolphin, on the title screen, with no memory trouble (2026-12-23); not tried in a world there.
  Its item icons are drawn here too (`pack_pictures.cpp`, 1 to 2 s a pack) and go to `falcon/game/falcon_cache/icons`: a Wii took 7 minutes over
  a pack, with a game going on in front of it, and since 0.32.0 the consoles draw none. A `.zip` the player copied to the card by hand gets
  them at the next build or the next pack that is added; until then its items are drawn as they are first seen.
* **Data packs** stay a `.zip` too (64 MB at most). They go to `falcon/game/datapacks`, where the game offers them for new worlds (Create World, More Options, Data
  Packs), or into the `datapacks` folder of one world on the card, where they are on the next time it is played. The tab then says what of the pack the game does
  not read (`docs/data-packs.md`), and warns when a pack changes the land of a world that is there already. A data pack that holds pictures as well is also put with
  the resource packs, which is where the player turns those on.

## What is taken from the Legacy4J mod

The eleven category tab pictures (`lce:icon_*` in `icons.bin`) in the console edition's standard look, and four menu sounds: moving with the d-pad,
back, a press, and a craft that cannot be made (`legacy4j.cpp`). The mod moved some of them over time: in its index, 1.21 `.jar`s from 1.8 on have all
of it (the press sound in an older place until 1.8.0). 1.7 names its icons differently and is only taken if they are 32 x 32 (2026-12-23, by file name). The sounds go to `falcon/data/assets/minecraft/sounds/falcon_ui/` and are
listed in `assets/falcon/sounds.json`, which is always written: empty, the game uses its ordinary click.

**The builder must never carry, download or link straight to these files, and none go in the repository.** The mod is LGPL-3.0 (its older
`.jar`s say MIT), but some of its art and sounds appear to be the console edition's own, which its licence cannot cover. The player brings their
own copy, and the finished card is for them alone (its `README.txt` says so).

## The mobs' animations

The game keeps its keyframed animations (the warden's, frog's, camel's and so on) in code, so they are not in this repository. The builder reads them out of the
player's own `.jar` into `falcon/data/keyframe-animations.txt` (`tools/animation_reader.cpp`; it refuses a class that is anything but a list of keyframes).
For the PC game's data folder: `falcon_make_animations <client .jar> <data folder>/keyframe-animations.txt`. Without the file the game runs and says so
in the log, and those mobs move less.

## The data tables

Firecrest reads some 17 tables that no file of the game holds: what each block and item is, block shapes, the mobs' models, the creative inventory. They are
made on the player's PC from the player's own copy. `tables/GameTables.java` asks the game's own classes and writes them; the builder
(`src/tables.cpp`) runs it once, hidden, in about 10 seconds. It needs the game's libraries and a Java 25 with its compiler. Both come from the player's
launcher if it has them, else from Mojang (up to 75 MB and 100 MB, checked against their hashes, deleted afterwards). The first time needs the internet.
`FALCON_LAUNCHER_FETCH_JAVA=1` always fetches Java (for tests).

For development, `falcon_fetch_game <folder> launcher/tables/GameTables.java` makes a whole data folder, with the game's files and sounds.

## Build

Build the consoles' programs first (`ports/wii/README.md`, `ports/3ds/CMakeLists.txt`), so that `build-wii/` has `falcon_wii_game.dol` and `falcon_wii_forwarder.dol` and
`build-3ds/` has `falcon_3ds_game.3dsx` (without that one the builder offers the Wii only; `FALCON_3DS_GAME` says where else it is). Then,
with Visual Studio's tools and Python:

```
cmake --preset release
cmake --build --preset launcher
```

The result is `dist-launcher\FirecrestBuilder.exe` (40 MB, one file). It carries the page, the PC game, the consoles' programs, WebView2's loader and the source of
the table maker (below). It carries nothing of the
game, no console keys and no certificates: Nintendo's public certificates are fetched from its update server and checked against a hash.

**It closes at once:** a file built from a sandboxed tool in a folder labelled "low" runs with low rights and cannot write its settings. After each such build:
`icacls dist-launcher\FirecrestBuilder.exe /setintegritylevel medium`. The program is not signed, so SmartScreen may ask about it as well.

To add a console: an entry in `App::App`'s `consoles`, a file like `wii.cpp` that lists what its package holds, and its steps in `ui/index.html`.

Tests (no window, no network): `falcon_launcher_tests`. On other systems only the logic builds, with `falcon_fetch_game`, which CI uses to get the
game's files.

## Without a window

```
FirecrestBuilder.exe --build <wii | 3ds> --out <file.zip | folder> [--legacy4j <mod.jar>] [--jar <client.jar>]
FirecrestBuilder.exe --build 3ds --wifi <address | auto> [--no-music] [--legacy4j <mod.jar>] [--jar <client.jar>]
```

Without `--jar` the installed game is looked for. Exit code 0 when it is built. The log is `%LOCALAPPDATA%\Falcon\logs\launcher.log`, and goes to stderr too with `FALCON_LAUNCHER_LOG_STDERR=1`.
For development: `--screenshot <png> [--wait <ms>]`, `--devtools`.

## Where things live

`%LOCALAPPDATA%\Falcon\` (`FALCON_LAUNCHER_HOME` changes it): `builder.json` the choices, `builder\` the unpacked game files, packs and downloads (about
150 MB, more when the sounds had to be downloaded; can be deleted), `webview\` the
window's profile.

## Accounts

Servers in online mode need a signed-in player. The Accounts tab adds an account to the card and the game picks who plays from those on it (Play Game,
Join; Ty, 2026-12-23). Microsoft gives a code, the player enters it on Microsoft's page in their browser and signs in there, so Firecrest never sees the
password (the device code flow). The token it gets becomes Xbox Live, XSTS and Minecraft tokens in turn (`src/net/sign_in.cpp`, the same code in both).
The card gets `falcon/game/accounts/<id>.json` with the long-lived token, which the game renews from; nothing of it stays on the PC, and it never goes into
a .zip. Whoever has the card can play as the account: the tab says so.

It uses **an application of Firecrest's own**. There is none yet, so the tab says "Coming Soon!" and the game hides its accounts until `kClientId` in `include/falcon/net/sign_in.hpp` is filled in
(to try an id without a new build: the line `FALCON_MS_CLIENT_ID=<id>` in the card's `falcon/args.txt`, or that environment variable on a PC). Once, by
the project's owner:

0. A personal Microsoft account needs a directory first, or Entra refuses it (AADSTS90123, 2026-12-23). An Azure free account is the way
   Microsoft names: https://azure.microsoft.com/free. It asks for a credit or debit card to check who you are; registering an application costs nothing.
1. At https://portal.azure.com, Microsoft Entra ID, App registrations, New registration: name "Firecrest", supported accounts "Personal Microsoft accounts only",
   no redirect address.
2. In it, Authentication: turn on "Allow public client flows". No secret and no other permission is needed.
3. Copy "Application (client) ID" from its Overview into `kClientId`. It is not a secret.
4. Ask Mojang to let it use Minecraft accounts: https://aka.ms/mce-reviewappid. New applications are looked at by hand; Horizon's notes say days to
   weeks. Until then Microsoft's part works and Minecraft's answers 403.

## Not checked

A whole Legacy4J `.jar` (one was put together from its files), the result on a real Wii, and packs put on a real card this way (the emulators read them, 2026-12-28).
