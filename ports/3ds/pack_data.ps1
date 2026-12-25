# Packs the game's data into build-3ds\data.romfs, the one file the 3DS game reads it from; send_data.ps1 sends it to the console. It holds the player's
# own game data: never publish it. No world, option or sign-in is in it.
#
#   ports\3ds\pack_data.ps1 [-From <the falcon folder of a Wii card>] [-NoMusic] [-Report] [-Legacy4J <the falcon folder of a card Firecrest Builder made>]
#
# -NoMusic: without the 250 MB of music played in worlds. -Report: the game sends what it prints to the PC that asks (send_3ds.ps1 -Program game).
# -Legacy4J: the icons with the console edition's tab pictures and its menu sounds, which the builder took from the player's own Legacy4J .jar.
param([string] $From = "build-wii\sd\falcon", [switch] $NoMusic, [switch] $Report, [string] $Legacy4J)
$ErrorActionPreference = 'Stop'
$to = "build-3ds\data"
$music = "$((Resolve-Path $From).Path)\data\assets\minecraft\sounds\music\game"
$leave = if ($NoMusic) { @("/XD", "accounts", $music) } else { @("/XD", "accounts") }
if ($NoMusic) { Remove-Item -Recurse -Force "$to\data\assets\minecraft\sounds\music\game" -ErrorAction SilentlyContinue }  # (/MIR leaves what /XD names)
Remove-Item "$to\args.txt" -ErrorAction SilentlyContinue
foreach ($pair in @("data", "data"), @("game\falcon_cache", "falcon_cache")) {
    robocopy "$From\$($pair[0])" "$to\$($pair[1])" /MIR /MT:16 /XF token.txt .horizon-prepare.lock $leave /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "could not copy $($pair[0]) (robocopy $LASTEXITCODE)" }
}
Copy-Item "$(if ($Legacy4J) { $Legacy4J } else { $From })\icons.bin" $to
if ($Legacy4J) {
    foreach ($folder in "falcon", "minecraft\sounds\falcon_ui") {
        New-Item -ItemType Directory -Force "$to\data\assets\$folder" | Out-Null
        Copy-Item "$Legacy4J\data\assets\$folder\*" "$to\data\assets\$folder"
    }
}
[IO.File]::WriteAllText("$to\falcon_cache\id", [guid]::NewGuid().ToString("N"))
[IO.File]::WriteAllLines("$to\falcon_options.txt", @("renderDistance:6", "lodsEnabled:false"))
if ($Report) { [IO.File]::WriteAllText("$to\args.txt", "FALCON_REPORT=1`n") }
& C:\devkitPro\tools\bin\mkromfs3ds.exe $to build-3ds\data.romfs
if ($LASTEXITCODE) { throw "mkromfs3ds failed" }
"build-3ds\data.romfs: {0:N0} MB" -f ((Get-Item build-3ds\data.romfs).Length / 1MB)
exit 0
