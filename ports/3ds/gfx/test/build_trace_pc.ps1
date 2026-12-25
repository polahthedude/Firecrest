# Builds the PC game that records its OpenGL calls (trace_gl.cpp) in build-3ds-gfx\pc.
#
#   ports\3ds\gfx\test\build_trace_pc.ps1 -Deps <a build\_deps folder that is already filled>
#
# Nothing is downloaded: the libraries are read from -Deps.
param([Parameter(Mandatory)] [string] $Deps)
$ErrorActionPreference = 'Continue'  # (a warning on stderr is not a failure)
$root = (Resolve-Path "$PSScriptRoot\..\..\..\..").Path
$vs = Get-ChildItem "C:\Program Files*\Microsoft Visual Studio\*\BuildTools\Common7\Tools\Microsoft.VisualStudio.DevShell.dll" | Select-Object -First 1
Import-Module $vs.FullName
$inst = $vs.Directory.Parent.Parent.FullName
Enter-VsDevShell -VsInstallPath $inst -SkipAutomaticLocation -DevCmdArguments "-arch=x64"
$cmake = "$inst\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$ninja = "$inst\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
$from = foreach ($d in "glfw", "nlohmann_json", "stb_image", "stb_image_write", "stb_vorbis", "miniaudio", "vulkan_headers") { "-DFETCHCONTENT_SOURCE_DIR_$($d.ToUpper())=$(($Deps -replace '\\','/'))/$d-src" }
& $cmake -S $root -B "$root\build-3ds-gfx\pc" -G Ninja "-DCMAKE_MAKE_PROGRAM=$ninja" -DCMAKE_BUILD_TYPE=Release -DFALCON_CCACHE=OFF -DFALCON_VULKAN=OFF -DFALCON_BUILD_LAUNCHER=OFF "-DFALCON_DIST_DIR=$($root -replace '\\','/')/build-3ds-gfx/dist" `
    "-DCMAKE_PROJECT_Falcon_INCLUDE=$(("$PSScriptRoot\trace_pc.cmake") -replace '\\','/')" -DFETCHCONTENT_FULLY_DISCONNECTED=ON @from
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
& $cmake --build "$root\build-3ds-gfx\pc" --target falcon_client
exit $LASTEXITCODE
