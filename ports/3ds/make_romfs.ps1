# Puts together the game data the chunk test reads, in build-3ds\romfs. The build packs it into the .3dsx (its "romfs:/"), so one file is the
# whole test. Run it once before the build, and again when the data changes. The .3dsx then holds the player's own game data: never publish it.
#
#   ports\3ds\make_romfs.ps1 [-From <the falcon folder of a Wii card made on this PC>]
param([string] $From = "build-wii\sd\falcon")
$ErrorActionPreference = 'Stop'
$to = "build-3ds\romfs"
foreach ($folder in "data\data\minecraft\worldgen", "data\data\minecraft\structure", "data\data\minecraft\tags", "data\worldgen\blocks", "data\biome-parameters") {
    robocopy "$From\$folder" "$to\$folder" /MIR /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "could not copy $folder (robocopy $LASTEXITCODE)" }
}
New-Item -ItemType Directory -Force "$to\cache" | Out-Null
Copy-Item "$From\cache\blocks.cache", "$From\cache\collision.cache" "$to\cache"
Copy-Item "$From\data\block-behaviours.json" "$to\data"
$size = (Get-ChildItem $to -Recurse -File | Measure-Object Length -Sum).Sum / 1MB
"${to}: {0:N1} MB" -f $size
exit 0
