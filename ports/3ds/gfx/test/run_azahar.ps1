# Plays the recordings in build-3ds-gfx\traces in Azahar with no clicks: the pictures (.bmp) and result.txt come back beside them. Azahar is a copy of
# its own in build-3ds-gfx\azahar with a "user" folder beside it: your own Azahar's settings, card and games are never touched.
#
#   ports\3ds\gfx\test\run_azahar.ps1 [-Only menu] [-Azahar <folder>] [-TimeoutSeconds 300]
param([string] $Only = "*", [string] $Azahar = "$env:ProgramFiles\Azahar", [int] $TimeoutSeconds = 300)
$ErrorActionPreference = 'Stop'
$build = (Resolve-Path "$PSScriptRoot\..\..\..\..\build-3ds-gfx").Path
$own = "$build\azahar"
if (-not (Test-Path "$own\azahar.exe")) { Copy-Item -Recurse $Azahar $own }
$card = "$own\user\sdmc\3ds\falcon\gfx"
New-Item -ItemType Directory -Force "$own\user\config", $card | Out-Null
Remove-Item "$card\*"
Copy-Item "$build\traces\$Only.trace" $card
@"
[System]
is_new_3ds\default=false
is_new_3ds=true

[UI]
confirmClose\default=false
confirmClose=false
firstStart\default=false
firstStart=false

[Miscellaneous]
check_for_update_on_start\default=false
check_for_update_on_start=false
"@ | Set-Content -Encoding ascii "$own\user\config\qt-config.ini"
$process = Start-Process "$own\azahar.exe" -ArgumentList "`"$build\3ds\falcon_3ds_gfx.3dsx`"" -PassThru
$end = (Get-Date).AddSeconds($TimeoutSeconds)
$text = ""
while ($text -notmatch "(?m)^done" -and -not $process.HasExited -and (Get-Date) -lt $end) {
    Start-Sleep -Seconds 1
    if (Test-Path "$card\result.txt") {
        $stream = [IO.File]::Open("$card\result.txt", 'Open', 'Read', 'ReadWrite')
        $text = (New-Object IO.StreamReader $stream).ReadToEnd()
        $stream.Close()
    }
}
if (-not $process.HasExited) { Stop-Process -Id $process.Id -Confirm:$false }
Copy-Item "$card\*.bmp", "$card\result.txt" "$build\traces" -ErrorAction SilentlyContinue
$text
if ($text -notmatch "(?m)^done") { Write-Warning "the test did not finish; Azahar's log: $own\user\log\azahar_log.txt"; exit 1 }
