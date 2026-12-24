# Builds the release preset (VS Build Tools 2026) and runs --compare-reference on Horizon's world into build\cap\<Out>.txt.
# usage: build_and_compare.ps1 [-Out name]   (set FALCON_CMP_* variables first for the debug output; see docs/decoration-pipeline.md)
param([string]$Out = 'cmp_run')
Set-Location (Resolve-Path "$PSScriptRoot\..\..")
$bt = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools'
Import-Module "$bt\Common7\Tools\Microsoft.VisualStudio.DevShell.dll"
Enter-VsDevShell -VsInstallPath $bt -SkipAutomaticLocation -DevCmdArguments "-arch=x64 -host_arch=x64" 2>$null | Out-Null
$log = & "$bt\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build --preset release 2>&1  # (captured first: a pipe that stops early stops the build)
$built = $LASTEXITCODE
$log | Select-String -Pattern " error |warning C" | Select-Object -First 15
"build: $built"
if ($built -ne 0) { exit 1 }
$d = (Get-ChildItem "$env:APPDATA\horizon-launcher\versions\*\.local\horizon-client\26.3" | Select-Object -Last 1).FullName
$env:TEMP = "$PWD\build\cap\tmp"; $env:TMP = $env:TEMP
$p = Start-Process -FilePath .\dist\Falcon.exe -ArgumentList @('--data', "`"$d`"", '--game-dir', 'build\cap\cmpgame', '--compare-reference', "`"$env:APPDATA\horizon\saves\New World`"") -RedirectStandardOutput "build\cap\$Out.txt" -RedirectStandardError "build\cap\$Out.txt.err" -NoNewWindow -PassThru
# (a crash leaves Falcon waiting in its crash handler: give up after 15 minutes, and say so)
if (-not $p.WaitForExit(15 * 60 * 1000)) { $p.Kill(); "run: killed after 15 minutes" } else { "run: $($p.ExitCode)" }
Select-String -Path "build\cap\$Out.txt.err" -Pattern "crashed" -Context 0,2 | ForEach-Object { $_.Line; $_.Context.PostContext }
