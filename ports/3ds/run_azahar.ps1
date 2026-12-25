# Runs the chunk test in Azahar with no clicks and prints what it wrote. Azahar is a copy of its own in build-3ds\azahar with a "user" folder
# beside it, so your own Azahar's settings, card and games are never touched. Its times are not a 3DS's: use it to check what is made, not how fast.
#
#   ports\3ds\run_azahar.ps1 [-Old] [-Quick] [-Azahar <folder>] [-TimeoutSeconds 1200]
param(
    [switch] $Old,  # (an old 3DS: 64 MB and two cores)
    [switch] $Quick,  # (the hashes and one core only)
    [string] $Azahar = "$env:ProgramFiles\Azahar",
    [int] $TimeoutSeconds = 1200
)
$ErrorActionPreference = 'Stop'
$build = (Resolve-Path "build-3ds").Path
$own = "$build\azahar"
if (-not (Test-Path "$own\azahar.exe")) { Copy-Item -Recurse $Azahar $own }
New-Item -ItemType Directory -Force "$own\user\config", "$own\user\sdmc" | Out-Null
Remove-Item -Recurse -Force "$own\user\sdmc\3ds" -ErrorAction SilentlyContinue  # (an empty card, as a console's may be)
New-Item -ItemType Directory -Force "$own\user\sdmc\3ds\falcon" | Out-Null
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

[Miscellaneous]
check_for_update_on_start\default=false
check_for_update_on_start=false
"@ | Set-Content -Encoding ascii "$own\user\config\qt-config.ini"
$result = "$own\user\sdmc\3ds\falcon\result.txt"
Remove-Item $result -ErrorAction SilentlyContinue
$process = Start-Process "$own\azahar.exe" -ArgumentList "`"$build\falcon_3ds_bench.3dsx`"" -PassThru
$end = (Get-Date).AddSeconds($TimeoutSeconds)
$finished = $false
while (-not $finished -and -not $process.HasExited -and (Get-Date) -lt $end) {
    Start-Sleep -Seconds 2
    # (opened as the program has it open, for writing)
    if (Test-Path $result) {
        $stream = [IO.File]::Open($result, 'Open', 'Read', 'ReadWrite')
        $text = (New-Object IO.StreamReader $stream).ReadToEnd()
        $stream.Close()
        $finished = $text -match "(?m)^done in"
    }
}
if (-not $process.HasExited) { Stop-Process -Id $process.Id -Confirm:$false }
$text
if (-not $finished) { Write-Warning "the test did not finish; Azahar's log: $own\user\log\azahar_log.txt"; exit 1 }
