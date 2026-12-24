param(
    [string]$From = '',     # a folder that holds the tables (default: the newest complete horizon-launcher export of 26.4.1 on this PC)
    [Parameter(Mandatory = $true)][string]$Out  # the .zip to write
)
# Makes the zip of Falcon's data tables that the builder carries (launcher/CMakeLists.txt runs this): numbers and names of blocks and items,
# block shapes and other facts about the game's data, made from it by an exporter. No textures, sounds or code of the game.
$ErrorActionPreference = 'Stop'
$files = @('registries.json', 'model-states.json', 'gameplay-facts.json', 'facts.json', 'items.json', 'block-behaviours.json', 'cached-collision.nbt', 'creative-inventory.json', 'entity-models.json', 'movement-properties.nbt', 'commands.json',
    'command-registries.json', 'attributes.json', 'map-colors.txt', 'worldgen/blocks/structure-blocks.json', 'biome-parameters/overworld.json', 'biome-parameters/nether.json')
if (-not $From) {
    $From = Get-ChildItem (Join-Path $env:APPDATA 'horizon-launcher\versions') -Directory -ErrorAction SilentlyContinue | ForEach-Object { Join-Path $_.FullName '.local\horizon-client\26.4.1' } |
        Where-Object { $at = $_; -not ($files | Where-Object { -not (Test-Path (Join-Path $at $_)) }) } |  # (one that has them all)
        Sort-Object { (Get-Item (Join-Path $_ 'registries.json')).LastWriteTime } | Select-Object -Last 1
}
if (-not $From -or -not (Test-Path $From)) { throw 'no folder with all of the tables: pass -From (map-colors.txt is from tools/worldgen_truth/map_colors.ps1)' }
foreach ($f in $files) { if (-not (Test-Path (Join-Path $From $f))) { throw "$f is not in $From" } }
Remove-Item $Out -ErrorAction SilentlyContinue
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::Open($Out, 'Create')
try {
    foreach ($f in $files) { [void][System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($archive, (Join-Path $From $f), $f, [System.IO.Compression.CompressionLevel]::Optimal) }
} finally { $archive.Dispose() }
"{0}  {1} bytes, from {2}" -f $Out, (Get-Item $Out).Length, $From
