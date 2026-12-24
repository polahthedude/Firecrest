# Puts the latest Wii build into your own Dolphin's SD card image, for a Dolphin whose SD folder sync is off (Config > Wii > SD card:
# the sync makes the whole 2 GB image again from the folder at every boot, ~50 s before the game even starts).
# Run it after every build, before starting the game: it writes the newest game and every file of build-wii\sd that changed (~5 s); your
# worlds, logs, settings and sign-in on the card are left alone.
#   ports\wii\update_sd.ps1 [-Image <WiiSD.raw>]
param([string] $Image = "$env:APPDATA\Dolphin Emulator\Load\WiiSD.raw")
$ErrorActionPreference = 'Stop'
if (-not (Test-Path $Image)) { throw "no card image at $Image" }
$busy = Get-Process -Name Dolphin -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowTitle -like '*|*' }  # (the title names the game's renderer while one runs)
if ($busy) { throw "a Dolphin is running a game (pid $($busy.Id -join ', ')): stop the game first, its card is in use" }
python -I ports\wii\sd_put.py $Image sync "build-wii\sd" --seed falcon/game --seed falcon/cache --skip apps/falcon_game/boot.dol --skip falcon/token.txt
if ($LASTEXITCODE) { throw "could not bring $Image up to date with build-wii\sd" }
# (falcon/game is only seeded, as the worlds and options there are yours; the recipes and blocks made ready on the PC are data and go with
# every build: with recipes of an older format the first world reads ~1,400 recipe files, and the Wii takes the blocks and their shapes as they
# are: 26.3's beside 26.4.1's data made a wrong world, or ran out of memory)
foreach ($file in "falcon/game/falcon_cache/recipes.cache", "falcon/game/falcon_cache/blocks.cache", "falcon/game/falcon_cache/collision.cache", "falcon/cache/blocks.cache", "falcon/cache/collision.cache") {
    $from = "build-wii\sd\" + $file.Replace('/', '\')
    if (Test-Path $from) { python -I ports\wii\sd_put.py $Image put $file $from }
}
Copy-Item "build-wii\falcon_wii_game.dol" "build-wii\sd\apps\falcon_game\boot.dol" -Force  # (the file Dolphin itself opens)
python -I ports\wii\sd_put.py $Image put apps/falcon_game/boot.dol "build-wii\falcon_wii_game.dol"
if ($LASTEXITCODE) { throw "could not write the game into $Image" }
"the game: build of $((Get-Item 'build-wii\falcon_wii_game.dol').LastWriteTime)"
