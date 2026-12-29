<p align="center"><img src="resources/firecrest.svg" width="140" alt="The Firecrest logo"></p>

# Firecrest


An open-source client for **Minecraft: Java Edition 26.4.1**, written in C++. It runs on **Windows**, on a homebrewed **Nintendo Wii** and on a homebrewed **New Nintendo 3DS** or New 2DS XL.

> **Firecrest is in beta.** Expect bugs and missing features, report them with an issue or fix it yourself and open a pull request.

**You need your own copy of Minecraft: Java Edition.** Firecrest ships no assets or code of the game: it reads them from the copy installed on your PC.

![A forest beside a deep chasm, drawn by Firecrest with the player's own game files](docs/screenshots/chasm.jpg)

## What works

- **Singleplayer:** Almost complete parity with 26.4.1, with optimizations made per-platform.
- **Multiplayer:** servers with `online-mode=false`. Servers that check accounts need a sign-in, which is not available yet.
- **Resource packs and data packs:** find them on Modrinth in the game itself ("Get More Packs"), or in Firecrest Builder, which puts them on your console's card.
- **On the Wii:** console-style menus, with a Wii Remote and Nunchuk, a Classic Controller, a GameCube controller, or a Remote and the Balance Board.

Not ready yet: account sign-in and mods. Firecrest Builder puts resource packs and data packs on the console's card; most data packs work (`docs/data-packs.md` says what does not). The Wii is slower than a PC (shocker), and while chunk generation is heavily optimized, it's still a little slow.

## Get started

1. Install **Minecraft: Java Edition 26.4.1** with the Minecraft Launcher and start it once.
2. Download `FirecrestBuilder.exe` from [Releases](../../releases) and open it. It isn't signed, so Windows may warn you.
3. **To play on your PC,** press **Play**.
4. **To play on a console,** open **Consoles** and follow the steps. Your system of choice will likely need to be modded, so do that first.

Your Minecraft installation is not changed. A finished SD card holds files from your own game, so please don't share it.

## Your account

When sign-in is available, you'll enter a code on Microsoft's page. Firecrest never sees your password. It will only be needed for servers that
check accounts.

## Build it yourself

You need CMake 3.20, Ninja and a C++20 compiler (Visual Studio Build Tools on Windows).

```sh
cmake --preset release
cmake --build --preset release
```

The game ends up in `dist/`. It also needs tables made from your own copy of the game: [launcher/tables/GameTables.java](launcher/tables/GameTables.java)
makes them, and Firecrest Builder runs it for you. For the other parts, see [Firecrest Builder](launcher/README.md) and [the Wii version](ports/wii/README.md).

## Credits and licence

Firecrest is based on **[Falcon](https://github.com/itarqos5/Falcon)**, a C++ client by itarqos5, and has been changed a great deal since. The program files and code
still use Falcon's name inside. Both are under the [Apache License 2.0](LICENSE). The libraries Firecrest uses are in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

**NOT AN OFFICIAL MINECRAFT PRODUCT. NOT APPROVED BY OR ASSOCIATED WITH MOJANG OR MICROSOFT.** Minecraft is a trademark of Mojang Synergies AB. Firecrest is not
associated with Nintendo either.
