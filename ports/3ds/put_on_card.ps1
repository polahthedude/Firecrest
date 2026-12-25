# Puts the game and its data on a 3DS's SD card in this PC's reader. Worlds, options and logs already there are kept; a sign-in is never copied.
#
#   ports\3ds\put_on_card.ps1 -Card E:\ [-From <the falcon folder of a Wii card>] [-Report]
#
# -Report: the game sends what it prints to the PC that asks (send_3ds.ps1 -Program game -ListenOnly). Off otherwise.
param(
    [Parameter(Mandatory)] [string] $Card,
    [string] $From = "build-wii\sd\falcon",
    [switch] $Report
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path "$Card\Nintendo 3DS")) { throw "$Card does not look like a 3DS's card (it has no 'Nintendo 3DS' folder)" }
$to = "$Card\3ds\falcon"
New-Item -ItemType Directory -Force "$to\game" | Out-Null
foreach ($name in "data", "cache", "game\falcon_cache") {
    # (/FFT: a FAT card keeps times to 2 s; /MIR on these folders only: nothing of the player's is in them)
    robocopy "$From\$name" "$to\$name" /MIR /FFT /XF token.txt /XD accounts /NFL /NDL /NJH /NP | Out-Host
    if ($LASTEXITCODE -ge 8) { throw "could not copy $name (robocopy $LASTEXITCODE)" }
}
Copy-Item "$From\icons.bin" $to
if (-not (Test-Path "$to\game\falcon_options.txt")) { [IO.File]::WriteAllLines("$to\game\falcon_options.txt", @("renderDistance:6", "lodsEnabled:false")) }
$lines = @("--assets", "sdmc:/3ds/falcon/data/assets", "--data", "sdmc:/3ds/falcon/data", "--game-dir", "sdmc:/3ds/falcon/game")
if ($Report) { $lines = @("FALCON_REPORT=1") + $lines }
[IO.File]::WriteAllLines("$to\args.txt", $lines)
$program = "build-3ds\falcon_3ds_game.3dsx"
Copy-Item $program "$Card\3ds\Firecrest.3dsx"
if ((Get-FileHash $program).Hash -ne (Get-FileHash "$Card\3ds\Firecrest.3dsx").Hash) { throw "the game on the card is not the one that was copied" }
"Firecrest is on ${Card}: in the Homebrew Launcher, start Firecrest"
if (-not (Test-Path "$Card\3ds\dspfirm.cdc")) { Write-Warning "no 3ds\dspfirm.cdc on the card: the game will be silent until the console has made it (Luma's Rosalina menu, Miscellaneous options, Dump DSP firmware)" }
