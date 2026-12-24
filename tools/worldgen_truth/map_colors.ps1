# Writes map-colors.txt (every block state's MapColor, which the game keeps in code) into the game data folder Falcon reads, with the game's own
# jar (MapColors.java). Falcon's maps stay blank without it. Needs a JDK 25 and the 26.4.1 client from Prism Launcher.
param([Parameter(Mandatory)][string]$Data,   # the folder with the data tables
      [string]$Prism = "$env:APPDATA\PrismLauncher",
      [string]$Jdk = (Get-ChildItem 'C:\Program Files\Java\jdk-25*' | Select-Object -Last 1).FullName)
$Data = (Resolve-Path $Data).Path
Set-Location (Resolve-Path "$PSScriptRoot\..\..")
$cp = @("$Prism\libraries\com\mojang\minecraft\26.4.1\minecraft-26.4.1-client.jar")
foreach ($lib in (Get-Content "$Prism\meta\net.minecraft\26.4.1.json" -Raw | ConvertFrom-Json).libraries) {
    $g, $a, $v, $c = $lib.name.Split(':')
    $jar = "$Prism\libraries\$($g.Replace('.', '\'))\$a\$v\$a-$v$(if ($c) { "-$c" }).jar"
    if (Test-Path $jar) { $cp += $jar }
}
$out = 'build\worldgen_truth'
New-Item -ItemType Directory -Force $out | Out-Null
$cpText = $cp -join ';'
& "$Jdk\bin\javac.exe" -nowarn -cp $cpText -d $out tools\worldgen_truth\MapColors.java
if ($LASTEXITCODE -ne 0) { exit 1 }
& "$Jdk\bin\java.exe" -cp "$out;$cpText" MapColors "$Data\map-colors.txt"
if ($LASTEXITCODE -ne 0) { exit 1 }
Write-Host "wrote $Data\map-colors.txt"
