# Runs a Wii program in Dolphin with no clicks and prints what it wrote to the SD card.
#   -Program bench   the terrain test: prints sd:/falcon/result.txt
#   -Program viewer  the GX terrain viewer: flies a set path, prints sd:/falcon/viewer.txt, and copies its screenshots to build-wii\shots as PNG
#   -Program game    the game itself (ports/wii/game.cpp): prints sd:/falcon/game.txt
# Dolphin gets its own user folder (build-wii\dolphin-user), so the settings and SD card of your own Dolphin are never touched;
# its SD card is synced from build-wii\sd (made by make_sd.ps1), and the program powers off at the end when sd:/falcon/auto exists.
#
#   ports\wii\run_dolphin.ps1 [-Program bench|viewer] [-Dolphin <Dolphin.exe>] [-TimeoutSeconds 600]
param(
    [ValidateSet("bench", "viewer", "game")] [string] $Program = "bench",
    [string] $Dolphin = "$env:USERPROFILE\Desktop\WiineCraft\Dolphin-x64\Dolphin.exe",
    [int] $TimeoutSeconds = 600,
    [switch] $Debug,  # (Dolphin with its debugger windows: pause it to see the code, registers and call stack)
    [int] $GdbPort = 0,  # (not 0: Dolphin waits at the start for powerpc-eabi-gdb on this port, "target remote :PORT")
    [string[]] $ExtraArgs = @(),  # (lines added to this run's sd:/falcon/args.txt only, after the mirror; build-wii\sd is left alone)
    [string] $Sample = "",  # (written to this run's sd:/falcon/sample: "<seconds>", "<seconds> m" or "<seconds> w"; see game.cpp)
    [switch] $DumpAudio,  # (what the Wii plays goes to build-wii\dolphin-user\Dump\Audio\dspdump.wav instead of the speakers)
    [string] $Wiimote = "",  # (an ini of Dolphin's emulated Wii Remote for this run, its [Wiimote1] section: scripted buttons, an extension, the gyro)
    [switch] $Sync  # (make the card image again from build-wii\sd through Dolphin's own folder sync: ~50 s more; always for the viewer, whose
                    # shots come back that way)
)
$ErrorActionPreference = 'Stop'
$user = Join-Path (Resolve-Path "build-wii").Path "dolphin-user"
# Dolphin syncs a private copy of build-wii\sd: your own Dolphin may be syncing build-wii\sd itself, and two Dolphins writing one
# folder back at their ends left it half written ("SD card" errors). The copy is mirrored from build-wii\sd before each run.
$sd = Join-Path $user "sd"
# Without -Sync the run boots from the card image as it is (sd.raw), brought up to date first with every file of build-wii\sd that changed
# (ports\wii\sd_put.py sync, ~5 s): Dolphin's folder sync makes the whole 2 GB image again at every boot, ~50 of the ~60 s before the
# game starts. The worlds, options and caches on the image are the game's own and are left as they are.
$image = Join-Path $user "sd.raw"
$direct = -not $Sync -and $Program -ne "viewer" -and (Test-Path $image)
if (-not $direct) {
    robocopy (Resolve-Path "build-wii\sd").Path $sd /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "could not copy build-wii\sd to $sd (robocopy $LASTEXITCODE)" }
}
$app = @{ bench = "falcon_bench"; viewer = "falcon_viewer"; game = "falcon_game" }[$Program]
$out = @{ bench = "result.txt"; viewer = "viewer.txt"; game = "game.txt" }[$Program]
$built = Join-Path (Resolve-Path "build-wii").Path "falcon_wii_$Program.dol"  # (the latest build, even if build-wii\sd has an older one)
if (Test-Path $built) { Copy-Item $built "$sd\apps\$app\boot.dol" -Force }
if ($direct) {
    # (boot.dol, the build's, and args.txt, the run's, are put below; a sign-in is not copied by a script)
    python -I ports\wii\sd_put.py $image sync "build-wii\sd" --seed falcon/game --seed falcon/cache --skip "apps/$app/boot.dol" --skip falcon/args.txt --skip falcon/token.txt
    if ($LASTEXITCODE) { throw "could not bring $image up to date with build-wii\sd" }
    $put = { param($where, $file) python -I ports\wii\sd_put.py $image put $where $file; if ($LASTEXITCODE) { throw "could not write $where into $image" } }
    foreach ($table in "blocks", "collision") {  # (as in update_sd.ps1: the Wii takes these as they are, and a seeded folder keeps its old ones)
        foreach ($folder in "falcon/cache", "falcon/game/falcon_cache") {
            if (Test-Path "build-wii\sd\$folder\$table.cache") { & $put "$folder/$table.cache" "build-wii\sd\$folder\$table.cache" }
        }
    }
    & $put "apps/$app/boot.dol" $(if (Test-Path $built) { $built } else { "build-wii\sd\apps\$app\boot.dol" })
    $argsFile = Join-Path $user "args.txt"
    Copy-Item "build-wii\sd\falcon\args.txt" $argsFile -Force
    if ($ExtraArgs.Count -gt 0) { Add-Content -Encoding ascii $argsFile $ExtraArgs }
    & $put "falcon/args.txt" $argsFile
    Set-Content -Encoding ascii "$user\auto" "1"
    & $put "falcon/auto" "$user\auto"
    if ($Sample) { Set-Content -Encoding ascii "$user\sample" $Sample; & $put "falcon/sample" "$user\sample" }
    python -I ports\wii\sd_put.py $image del "falcon/$out"
}
if (-not $direct -and $ExtraArgs.Count -gt 0) { Add-Content -Encoding ascii "$sd\falcon\args.txt" $ExtraArgs }
if ($Sample -and -not $direct) { Set-Content -Encoding ascii "$sd\falcon\sample" $Sample }
if (-not (Test-Path "$sd\apps\$app\boot.dol")) { throw "no $app on the SD folder: run ports\wii\make_sd.ps1 first" }

New-Item -ItemType Directory -Force "$user\Config" | Out-Null
@"
[Analytics]
Enabled = False
PermissionAsked = True
[General]
GDBPort = $(if ($GdbPort) { $GdbPort } else { -1 })
WiiSDCardSyncFolder = $sd
WiiSDCardPath = $user\sd.raw
[Core]
WiiSDCard = True
WiiSDCardAllowWrites = True
WiiSDCardEnableFolderSync = $(if ($direct) { 'False' } else { 'True' })
SIDevice0 = $(if ($Wiimote) { 0 } else { 6 })
MMU = $(if ($env:FALCON_DOLPHIN_MMU) { 'True' } else { 'False' })
EmulationSpeed = $(if ($env:FALCON_DOLPHIN_SPEED) { $env:FALCON_DOLPHIN_SPEED } else { '1.0' })
[Interface]
ConfirmStop = False
[Movie]
DumpFrames = $(if ($env:FALCON_DOLPHIN_FRAMES) { 'True' } else { 'False' })
[Input]
BackgroundInput = $(if ($Wiimote) { 'True' } else { 'False' })
[DSP]
DumpAudio = $(if ($DumpAudio) { 'True' } else { 'False' })
Backend = $(if ($DumpAudio -or $env:FALCON_DOLPHIN_SPEED) { 'No Audio Output' } else { 'Cubeb' })
"@ | Set-Content -Encoding ascii "$user\Config\Dolphin.ini"
# (FALCON_DOLPHIN_FRAMES=1: every frame as a PNG in dolphin-user\Dump\Frames, for a look at a short run: ~0.5 MB each, delete them afterwards)
# Frame copies go to emulated RAM as on a real Wii (Dolphin's default keeps them on the PC's GPU only): the viewer writes its text into
# the frame buffer and its screenshots read it back.
@"
[Settings]
SafeTextureCacheColorSamples = $(if ($env:FALCON_DOLPHIN_SAFE_TEXTURES) {0} else {128})
DumpFramesAsImages = $(if ($env:FALCON_DOLPHIN_FRAMES) { 'True' } else { 'False' })
[Hacks]
XFBToTextureEnable = False
DeferEFBCopies = False
EFBAccessEnable = True
"@ | Set-Content -Encoding ascii "$user\Config\GFX.ini"
if (-not $direct) {
    Remove-Item -Force "$user\sd.raw", "$sd\falcon\$out", "$sd\falcon\shot*.bmp" -ErrorAction SilentlyContinue
    Set-Content -Encoding ascii "$sd\falcon\auto" "1"
}

$remote = "$user\Config\WiimoteNew.ini"
if ($Wiimote) {
    if (Test-Path $remote) { Copy-Item $remote "$remote.kept" -Force }
    Copy-Item $Wiimote $remote -Force
}
$arguments = @("-u", "`"$user`"", "-b", "-e", "`"$sd\apps\$app\boot.dol`"")
if ($Debug) { $arguments += "-d" }
# (a scripted run needs no one: minimized, its input open without the focus and the pad the keyboard plays unplugged (SIDevice0), so what is typed
# elsewhere stays out of it)
$p = Start-Process $Dolphin -ArgumentList $arguments -PassThru -WindowStyle $(if ($Wiimote) { 'Minimized' } else { 'Normal' })
if (-not $p.WaitForExit($TimeoutSeconds * 1000)) {
    Stop-Process $p -Force
    Write-Warning "Dolphin did not finish in $TimeoutSeconds s (stopped it); what the program had written, read from its card image:"
    $p.WaitForExit()
    if (-not $direct) { python ports\wii\sd_read.py "$user\sd.raw" "falcon/$out" }  # (a stopped Dolphin never writes its card back to the folder)
}
if ($Wiimote -and (Test-Path "$remote.kept")) { Move-Item "$remote.kept" $remote -Force }
if ($direct) {  # (the image is the card: what the program wrote is read out of it; the run's switches and a sign-in are taken off it)
    python -I ports\wii\sd_put.py $image get "falcon/$out" 2>$null
    if ($LASTEXITCODE) { Write-Warning "no $out came back from the SD card" }
    foreach ($gone in "falcon/auto", "falcon/sample", "falcon/token.txt") { python -I ports\wii\sd_put.py $image del $gone }
    return
}
Remove-Item -Force "$sd\falcon\auto", "$sd\falcon\token.txt" -ErrorAction SilentlyContinue  # (a sign-in put on the card for one run stays nowhere)
if (Test-Path "$sd\falcon\$out") { Get-Content "$sd\falcon\$out" } else { Write-Warning "no $out came back from the SD card" }

$shots = Get-ChildItem "$sd\falcon\shot*.bmp" -ErrorAction SilentlyContinue
if ($shots) {
    Add-Type -AssemblyName System.Drawing
    $dir = New-Item -ItemType Directory -Force "build-wii\shots"
    foreach ($s in $shots) {
        $png = Join-Path $dir.FullName ($s.BaseName + ".png")
        $img = [System.Drawing.Image]::FromFile($s.FullName)
        $img.Save($png, [System.Drawing.Imaging.ImageFormat]::Png)
        $img.Dispose()
        "screenshot: $png"
    }
}
