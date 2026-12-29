# Puts together what the Wii test needs on an SD card, in build-wii\sd (copy its contents to the card's root, or point Dolphin's
# "SD Card Sync Folder" at it):
#   apps\falcon_bench\boot.dol, meta.xml     the program, as the Homebrew Channel lists it
#   falcon\data\data\minecraft\worldgen\    the game's worldgen data (4.4 MB)
#   falcon\data\biome-parameters\           the biome parameter tables
#   falcon\cache\blocks.cache               the block registry, made on this PC (falcon_bench_chunks writes it)
#   falcon\data\data\minecraft\structure, tags, falcon\data\worldgen\blocks   what the world pipeline reads
#
#   ports\wii\make_sd.ps1 [-Data <the 26.4.1 data folder>] [-Cache <a blocks.cache>]
param(
    [string] $Data,
    [string] $Cache = "build\cap\tmp\falcon_bench_chunks\blocks.cache"
)
$ErrorActionPreference = 'Stop'
if (-not $Data) {
    $Data = Get-ChildItem (Join-Path $env:APPDATA "horizon-launcher\versions") -Directory | ForEach-Object { Join-Path $_.FullName ".local\horizon-client\26.4.1" } |
        Where-Object { Test-Path "$_\data\minecraft\worldgen" } | Select-Object -Last 1
}
if (-not (Test-Path "$Data\data\minecraft\worldgen")) { throw "no game data at '$Data' (pass -Data)" }
if (-not (Test-Path $Cache)) { throw "no blocks.cache at '$Cache': run build\tests\falcon_bench_chunks.exe once (it writes one), or pass -Cache" }
if (-not (Test-Path "build-wii\falcon_wii_bench.dol")) { throw "build the program first: C:\devkitPro\msys2\usr\bin\bash.exe -l ports/wii/build.sh" }

$sd = "build-wii\sd"
Remove-Item -Recurse -Force $sd -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$sd\apps\falcon_bench", "$sd\falcon\data\data\minecraft", "$sd\falcon\cache" | Out-Null
Copy-Item "build-wii\falcon_wii_bench.dol" "$sd\apps\falcon_bench\boot.dol"
@"
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<app version="1">
  <name>Firecrest terrain test</name>
  <coder>Firecrest, based on Falcon</coder>
  <short_description>Times Firecrest's terrain generator</short_description>
  <long_description>Makes 16 chunks of seed 12345 and their light, and checks them against the PC. Results go to sd:/falcon/result.txt.</long_description>
</app>
"@ | Set-Content -Encoding utf8 "$sd\apps\falcon_bench\meta.xml"
if (Test-Path "build-wii\falcon_wii_viewer.dol") {
    New-Item -ItemType Directory -Force "$sd\apps\falcon_viewer" | Out-Null
    Copy-Item "build-wii\falcon_wii_viewer.dol" "$sd\apps\falcon_viewer\boot.dol"
    @"
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<app version="1">
  <name>Firecrest terrain viewer</name>
  <coder>Firecrest, based on Falcon</coder>
  <short_description>Flies over Firecrest's terrain, made live on the Wii</short_description>
  <long_description>D-pad turns, A/B or the Nunchuk stick move, +/- or C/Z go up and down, 1 saves a screenshot to sd:/falcon, HOME quits.</long_description>
</app>
"@ | Set-Content -Encoding utf8 "$sd\apps\falcon_viewer\meta.xml"
}
Copy-Item -Recurse "$Data\data\minecraft\worldgen" "$sd\falcon\data\data\minecraft\worldgen"
# The world pipeline (the game's features and structures): structure templates (7.6 MB), block and worldgen tags, the structure blocks table
Copy-Item -Recurse "$Data\data\minecraft\structure" "$sd\falcon\data\data\minecraft\structure"
Copy-Item -Recurse "$Data\data\minecraft\tags" "$sd\falcon\data\data\minecraft\tags"
New-Item -ItemType Directory -Force "$sd\falcon\data\worldgen\blocks" | Out-Null
Copy-Item "$Data\worldgen\blocks\structure-blocks.json" "$sd\falcon\data\worldgen\blocks\structure-blocks.json"
Copy-Item "$Data\block-behaviours.json" "$sd\falcon\data\block-behaviours.json"  # (which plants stand on what)
# The block shapes as a PC made them from cached-collision.nbt and movement-properties.nbt (10 MB of NBT, too much to parse on the Wii)
$collision = Join-Path (Split-Path $Cache) "collision.cache"
if (-not (Test-Path $collision)) { throw "no collision.cache beside '$Cache': run build\tests\falcon_bench_chunks.exe --pipeline once" }
Copy-Item $collision "$sd\falcon\cache\collision.cache"
# The colours of maps (tools/worldgen_truth/map_colors.ps1 writes them, into one of the data folders): without them every map is blank
$mapColors = Get-Item "$Data\map-colors.txt", "$env:APPDATA\horizon-launcher\versions\*\.local\horizon-client\26.4.1\map-colors.txt" -ErrorAction SilentlyContinue | Select-Object -First 1
if ($mapColors) { Copy-Item $mapColors.FullName "$sd\falcon\data\map-colors.txt" } else { Write-Warning "no map-colors.txt (tools\worldgen_truth\map_colors.ps1): maps will be blank" }
if (Test-Path "$Data\biome-parameters") { Copy-Item -Recurse "$Data\biome-parameters" "$sd\falcon\data\biome-parameters" }
Copy-Item $Cache "$sd\falcon\cache\blocks.cache"
# The PC's blocks, so the Wii can say where its own differ (falcon_bench_chunks --size 4 --dump build\cap\pc_blocks.bin)
if (Test-Path "build\cap\pc_blocks.bin") { Copy-Item "build\cap\pc_blocks.bin" "$sd\falcon\pc_blocks.bin" }
# The block models and pictures the viewer draws with (build\tests\falcon_bake_wii.exe build\cap\wii_models.bin)
if (Test-Path "build\cap\wii_models.bin") { Copy-Item "build\cap\wii_models.bin" "$sd\falcon\models.bin" }
# The item icons, baked at 32 pixels (build\tests\falcon_bake_icons.exe build\cap\wii_icons.bin): read instead of drawn on the Wii
if (Test-Path "build\cap\wii_icons.bin") { Copy-Item "build\cap\wii_icons.bin" "$sd\falcon\icons.bin" }
# The recipes as a PC read them (falcon_item_tests writes this cache): read on the Wii, ~1,400 recipe files took minutes of the game
# threads' time while the world was being made. The Wii takes it while registries.json and the item count are the same.
$recipes = "build\cap\tmp\falcon_items_test_cache\recipes.cache"
if (Test-Path $recipes) { New-Item -ItemType Directory -Force "$sd\falcon\game\falcon_cache" | Out-Null; Copy-Item $recipes "$sd\falcon\game\falcon_cache\recipes.cache" }
# The whole game (falcon_wii_game.dol): all of the data folder but the other languages (it plays in English for now),
# and the test world (the game folder of build\cap\mem.sh: saves\New World and its options).
if (Test-Path "build-wii\falcon_wii_game.dol") {
    New-Item -ItemType Directory -Force "$sd\apps\falcon_game" | Out-Null
    Copy-Item "build-wii\falcon_wii_game.dol" "$sd\apps\falcon_game\boot.dol"
    @"
<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<app version="1">
  <name>Firecrest</name>
  <coder>Firecrest, based on Falcon</coder>
  <short_description>The game (port in progress: nothing drawn yet)</short_description>
  <long_description>Plays sd:/falcon/game/saves/New World; what it does goes to sd:/falcon/game.txt. HOME quits.</long_description>
</app>
"@ | Set-Content -Encoding utf8 "$sd\apps\falcon_game\meta.xml"
    robocopy $Data "$sd\falcon\data" /E /NFL /NDL /NJH /NJS /NP /XD classes client-classes /XF horizon-data.bin *.log | Out-Null
    Get-ChildItem "$sd\falcon\data\assets\minecraft\lang" -File | Where-Object Name -ne "en_us.json" | Remove-Item
    # Its small files as one (docs/data-packs.md): the console finds and opens thousands of them before a world starts. And the built-in packs' item icons.
    if (Test-Path "build\tests\falcon_pack_files.exe") { & build\tests\falcon_pack_files.exe "$sd\falcon\data" "$sd\falcon\data\files.fcb" }
    if (Test-Path "build\tests\falcon_bake_icons.exe") {
        $env:FALCON_ASSETS_DIR = (Resolve-Path "$sd\falcon\data\assets").Path
        & build\tests\falcon_bake_icons.exe --each "$sd\falcon\data\pack_icons" "$sd\falcon\data\assets\minecraft\resourcepacks\programmer_art.zip" "$sd\falcon\data\assets\minecraft\resourcepacks\high_contrast.zip"
    }
    if (Test-Path "build\cap\game4") { robocopy "build\cap\game4" "$sd\falcon\game" /E /NFL /NDL /NJH /NJS /NP | Out-Null }
    # The Wii's distances: 3 chunks drawn, 5 simulated (the game's least)
    $options = "$sd\falcon\game\falcon_options.txt"
    if (Test-Path $options) {
        (Get-Content $options) -replace '^renderDistance:.*', 'renderDistance:3' | Set-Content -Encoding ascii $options
    }
}
$mb = (Get-ChildItem -Recurse $sd | Measure-Object Length -Sum).Sum / 1MB
"SD card folder ready: $((Resolve-Path $sd).Path) ({0:N1} MB)" -f $mb
