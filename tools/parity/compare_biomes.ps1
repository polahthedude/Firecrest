# Runs the features comparison around a sample chunk of each biome (no build) and scores the trees.
# usage: compare_biomes.ps1 [Tag] [comma-separated biome names]
param([string]$Tag = 'b', [string]$Only = "")
Set-Location (Resolve-Path "$PSScriptRoot\..\..")
$samples = [ordered]@{
    taiga = '44,-32'; old_growth_spruce_taiga = '40,-16'; jungle = '-76,-24'; bamboo_jungle = '-64,0'; savanna = '-32,-60';
    cherry_grove = '20,-40'; dark_forest = '-40,8'; dappled_forest = '32,20'; grove = '-4,-36'; meadow = '24,-36'; flower_forest = '-80,40'; pale_garden = '-52,52'
    # phase 4: snow and ice, oceans, caves
    snowy_slopes = '36,-44'; frozen_peaks = '16,-44'; jagged_peaks = '16,16'; lukewarm_ocean = '-64,-28'; deep_ocean = '4,-76'; cold_ocean = '28,-72'
    dripstone_caves = '12,-36'; lush_caves = '-76,-12'; plains = '40,-52'
}
$d = (Get-ChildItem "$env:APPDATA\horizon-launcher\versions\*\.local\horizon-client\26.3" | Select-Object -Last 1).FullName
$env:TEMP = "$PWD\build\cap\tmp"; $env:TMP = $env:TEMP
$env:FALCON_CMP_TREES = '1'; $env:FALCON_TREE_TRACE = '1'
$scratch = $PSScriptRoot
foreach ($name in $samples.Keys) {
    if ($Only -ne "" -and -not ($Only.Split(",") -contains $name)) { continue }
    $at = $samples[$name]
    $env:FALCON_CMP_AT = $at
    $out = "cmp_${Tag}_$name"
    $p = Start-Process -FilePath .\dist\Falcon.exe -ArgumentList @('--data', "`"$d`"", '--game-dir', 'build\cap\cmpgame', '--compare-reference', "`"$env:APPDATA\horizon\saves\New World`"") -RedirectStandardOutput "build\cap\$out.txt" -RedirectStandardError "build\cap\$out.err" -NoNewWindow -Wait -PassThru
    $xy = $at.Split(',')
    $same = (Select-String -Path "build\cap\$out.txt" -Pattern "same block" | Select-Object -Skip 4 -First 1).Line
    "== $name ($at) exit $($p.ExitCode): $same"
    python $scratch\tree_origins.py $out 0 $xy[0] $xy[1] | Select-Object -Last 1
}
