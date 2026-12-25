# Runs the chunk test, or the game, in Azahar with no clicks and prints what it wrote. Azahar is a copy of its own in build-3ds\azahar with a "user" folder
# beside it, so your own Azahar's settings, card and games are never touched. Its times are not a 3DS's: use it to check what is made, not how fast.
#
#   ports\3ds\run_azahar.ps1 [-Old] [-Quick] [-Azahar <folder>] [-TimeoutSeconds 1200]
#   ports\3ds\run_azahar.ps1 -Program game -From <the falcon folder of a Wii card> [-Arguments "--play","New World",...] [-Fresh]
#
# The game's card: -From's data, caches and icons are copied when they changed; its game folder (worlds, options) only the first time or with -Fresh, so a
# second run opens what the first one saved. A sign-in is never copied. -Arguments are the lines of args.txt after the folders; the run ends when the game does.
param(
    [switch] $Old,  # (an old 3DS: 64 MB and two cores)
    [switch] $Quick,  # (the hashes and one core only)
    [string] $Azahar = "$env:ProgramFiles\Azahar",
    [int] $TimeoutSeconds = 1200,
    [ValidateSet("bench", "game")] [string] $Program = "bench",
    [string] $From = "build-wii\sd\falcon",
    [string[]] $Arguments = @("--play", "New World", "--capture", "sdmc:/3ds/falcon/game.png", "--capture-after", "240"),
    [switch] $Fresh,
    [switch] $Sound  # (the game mixes its sound; nothing is heard: Azahar's volume is 0)
)
$ErrorActionPreference = 'Stop'
$build = (Resolve-Path "build-3ds").Path
$own = "$build\azahar"
if (-not (Test-Path "$own\azahar.exe")) { Copy-Item -Recurse $Azahar $own }
New-Item -ItemType Directory -Force "$own\user\config", "$own\user\sdmc" | Out-Null
$card = "$own\user\sdmc\3ds\falcon"
if ($Program -eq "bench") { Remove-Item -Recurse -Force "$own\user\sdmc\3ds" -ErrorAction SilentlyContinue }  # (an empty card, as a console's may be)
New-Item -ItemType Directory -Force $card | Out-Null
if ($Program -eq "game") {
    function Copy-Folder($name, $mirror) {
        robocopy "$From\$name" "$card\$name" $mirror /XF token.txt /XD accounts /NFL /NDL /NJH /NJS /NP | Out-Null
        if ($LASTEXITCODE -ge 8) { throw "could not copy $name (robocopy $LASTEXITCODE)" }
    }
    Copy-Folder "data" "/MIR"
    Copy-Folder "cache" "/MIR"
    Copy-Item "$From\icons.bin" $card
    if ($Fresh -or -not (Test-Path "$card\game")) {
        Copy-Folder "game" "/MIR"
        # A console's options: render distance 2, no far terrain
        $options = "$card\game\falcon_options.txt"
        if (Test-Path $options) {
            $kept = [IO.File]::ReadAllLines($options) -replace '^renderDistance:.*', 'renderDistance:2' -replace '^lodsEnabled:.*', 'lodsEnabled:false'
            [IO.File]::WriteAllLines($options, $kept)
        }
    }
    Remove-Item "$card\game.txt" -ErrorAction SilentlyContinue
    if ($Sound) { [IO.File]::WriteAllBytes("$own\user\sdmc\3ds\dspfirm.cdc", (New-Object byte[] 1024)) }  # (zeros: Azahar plays the DSP's part itself)
    $lines = @(if (-not $Sound) { "--mute" }) + @("--assets", "sdmc:/3ds/falcon/data/assets", "--data", "sdmc:/3ds/falcon/data", "--game-dir", "sdmc:/3ds/falcon/game") + $Arguments
    [IO.File]::WriteAllLines("$card\args.txt", $lines)  # (UTF-8 with no byte order mark)
}
Set-Content -Encoding ascii "$own\user\sdmc\3ds\falcon\auto" $(if ($Quick) { "quick" } else { "1" })
$new = if ($Old) { "false" } else { "true" }
@"
[System]
is_new_3ds\default=false
is_new_3ds=$new

[UI]
confirmClose\default=false
confirmClose=false
firstStart\default=false
firstStart=false

[Audio]
volume\default=false
volume=0
output_type\default=false
output_type=1

[Miscellaneous]
check_for_update_on_start\default=false
check_for_update_on_start=false
"@ | Set-Content -Encoding ascii "$own\user\config\qt-config.ini"
$result = if ($Program -eq "game") { "$card\game.txt" } else { "$card\result.txt" }
$last = if ($Program -eq "game") { "(?m)^ended with" } else { "(?m)^done in" }
Remove-Item $result -ErrorAction SilentlyContinue
$process = Start-Process "$own\azahar.exe" -ArgumentList "`"$build\falcon_3ds_$Program.3dsx`"" -PassThru
$end = (Get-Date).AddSeconds($TimeoutSeconds)
$finished = $false
while (-not $finished -and -not $process.HasExited -and (Get-Date) -lt $end) {
    Start-Sleep -Seconds 2
    # (opened as the program has it open, for writing)
    if (Test-Path $result) {
        $stream = [IO.File]::Open($result, 'Open', 'Read', 'ReadWrite')
        $text = (New-Object IO.StreamReader $stream).ReadToEnd()
        $stream.Close()
        $finished = $text -match $last
    }
}
if (-not $process.HasExited) { Stop-Process -Id $process.Id -Confirm:$false }
$text
if (-not $finished) { Write-Warning "it did not finish; Azahar's log: $own\user\log\azahar_log.txt"; exit 1 }
