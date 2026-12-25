# Sends the chunk test, or the game (-Program game), to a 3DS over Wi-Fi, starts it there and prints what it reports, as it goes. On the console: Homebrew Launcher, press Y; it
# shows its address. The PC does all the connecting, so Windows Firewall has nothing to ask. The report is kept in docs\logs\3ds-<day>\.
#
#   ports\3ds\send_3ds.ps1 -Address <the console's address> [-TimeoutMinutes 60] [-ListenOnly] [-Program game]
#
# The game reports only with FALCON_REPORT=1 in sdmc:/3ds/falcon/args.txt.
param(
    [Parameter(Mandatory)] [string] $Address,
    [int] $TimeoutMinutes = 60,
    [switch] $ListenOnly,  # (the test is running there already: only fetch its report, from the start)
    [ValidateSet("bench", "game")] [string] $Program = "bench"
)
$ErrorActionPreference = 'Stop'
if (-not $ListenOnly) {
    & C:\devkitPro\tools\bin\3dslink.exe -a $Address -r 5 build-3ds\falcon_3ds_$Program.3dsx
    if ($LASTEXITCODE) { throw "could not send it to ${Address}: is the Homebrew Launcher waiting (Y), on the same network as this PC?" }
}
$end = (Get-Date).AddMinutes($TimeoutMinutes)
$text = ""
$last = if ($Program -eq "game") { "(?m)^ended with" } else { "(?m)^done in" }
while ($text -notmatch $last -and (Get-Date) -lt $end) {
    $client = New-Object Net.Sockets.TcpClient
    try {
        if (-not $client.ConnectAsync($Address, 17492).Wait(3000)) { continue }
        if ($Program -eq "bench") { $text = "" }  # (each connection gets its report from the first line)
        $reader = New-Object IO.StreamReader $client.GetStream()
        while ($null -ne ($line = $reader.ReadLine())) {
            Write-Host $line
            $text += "$line`n"
            if ($line -match $last) { break }
        }
    } catch { Start-Sleep -Seconds 2 } finally { $client.Close() }
}
if (-not $text) { throw "nothing came back from $Address" }
$kind = if ($Program -eq "game") { "game" } elseif ($text -match "chunk test: New") { "new" } else { "old" }
$folder = "docs\logs\3ds-$(Get-Date -Format yyyy-MM-dd)"
New-Item -ItemType Directory -Force $folder | Out-Null
$file = "$folder\$kind-$(Get-Date -Format HHmm).txt"
$text | Set-Content -Encoding utf8 $file
"kept in $file"
if ($text -notmatch $last) { Write-Warning "it did not finish"; exit 1 }
