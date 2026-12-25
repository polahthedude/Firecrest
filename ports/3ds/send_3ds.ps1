# Sends the chunk test to a 3DS over Wi-Fi, starts it there and prints what it reports, as it goes. On the console: Homebrew Launcher, press Y; it
# shows its address. The PC does all the connecting, so Windows Firewall has nothing to ask. The report is kept in docs\logs\3ds-<day>\.
#
#   ports\3ds\send_3ds.ps1 -Address <the console's address> [-TimeoutMinutes 60] [-ListenOnly]
param(
    [Parameter(Mandatory)] [string] $Address,
    [int] $TimeoutMinutes = 60,
    [switch] $ListenOnly  # (the test is running there already: only fetch its report, from the start)
)
$ErrorActionPreference = 'Stop'
if (-not $ListenOnly) {
    & C:\devkitPro\tools\bin\3dslink.exe -a $Address -r 5 build-3ds\falcon_3ds_bench.3dsx
    if ($LASTEXITCODE) { throw "could not send it to ${Address}: is the Homebrew Launcher waiting (Y), on the same network as this PC?" }
}
$end = (Get-Date).AddMinutes($TimeoutMinutes)
$text = ""
while ($text -notmatch "(?m)^done in" -and (Get-Date) -lt $end) {
    $client = New-Object Net.Sockets.TcpClient
    try {
        if (-not $client.ConnectAsync($Address, 17492).Wait(3000)) { continue }
        $text = ""  # (each connection gets the report from its first line)
        $reader = New-Object IO.StreamReader $client.GetStream()
        while ($null -ne ($line = $reader.ReadLine())) {
            Write-Host $line
            $text += "$line`n"
            if ($line -match "^done in") { break }
        }
    } catch { Start-Sleep -Seconds 2 } finally { $client.Close() }
}
if (-not $text) { throw "nothing came back from $Address" }
$kind = if ($text -match "chunk test: New") { "new" } else { "old" }
$folder = "docs\logs\3ds-$(Get-Date -Format yyyy-MM-dd)"
New-Item -ItemType Directory -Force $folder | Out-Null
$file = "$folder\$kind-$(Get-Date -Format HHmm).txt"
$text | Set-Content -Encoding utf8 $file
"kept in $file"
if ($text -notmatch "(?m)^done in") { Write-Warning "it did not finish"; exit 1 }
