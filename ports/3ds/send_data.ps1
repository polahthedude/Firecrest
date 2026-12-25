# Sends build-3ds\data.romfs (pack_data.ps1) to a 3DS on which the game waits for its data: at its first start, or with SELECT held at the start.
# A transfer that breaks off goes on where it stopped.
#
#   ports\3ds\send_data.ps1 -Address <the console's address> [-TimeoutMinutes 120]
param([Parameter(Mandatory)] [string] $Address, [int] $TimeoutMinutes = 120)
$ErrorActionPreference = 'Stop'
$path = (Resolve-Path "build-3ds\data.romfs").Path
$size = (Get-Item $path).Length
$id = (Get-FileHash $path -Algorithm SHA256).Hash.ToLower()
function Read-Number($stream) {
    $bytes = New-Object byte[] 4
    for ($n = 0; $n -lt 4;) { $got = $stream.Read($bytes, $n, 4 - $n); if ($got -le 0) { throw "the console closed the connection" }; $n += $got }
    [BitConverter]::ToUInt32($bytes, 0)
}
$end = (Get-Date).AddMinutes($TimeoutMinutes)
while ((Get-Date) -lt $end) {
    $client = New-Object Net.Sockets.TcpClient
    $file = $null
    try {
        if (-not $client.ConnectAsync($Address, 17493).Wait(3000)) { continue }
        $client.SendTimeout = 30000
        $client.ReceiveTimeout = 60000
        $stream = $client.GetStream()
        $line = [Text.Encoding]::ASCII.GetBytes("FALCONDATA $id $size`n")
        $stream.Write($line, 0, $line.Length)
        $at = [long](Read-Number $stream)
        $file = [IO.File]::OpenRead($path)
        [void]$file.Seek($at, 'Begin')
        "sending from {0:N0} of {1:N0} MB" -f ($at / 1MB), ($size / 1MB)
        $buffer = New-Object byte[] 65536
        $clock = [Diagnostics.Stopwatch]::StartNew()
        $began = $at
        $said = 0
        while (($n = $file.Read($buffer, 0, $buffer.Length)) -gt 0) {
            $stream.Write($buffer, 0, $n)
            $at += $n
            if ($clock.Elapsed.TotalSeconds - $said -ge 20) { $said = $clock.Elapsed.TotalSeconds; "{0:N0} of {1:N0} MB, {2:N0} KB/s" -f ($at / 1MB), ($size / 1MB), (($at - $began) / 1KB / $said) }
        }
        if ((Read-Number $stream) -eq $size) { "all of it is on the console ({0:N0} s)" -f $clock.Elapsed.TotalSeconds; exit 0 }
    } catch {
        Write-Host $_.Exception.GetBaseException().Message
        Start-Sleep -Seconds 2
    } finally {
        if ($file) { $file.Close() }
        $client.Close()
    }
}
throw "the data did not get to $Address in $TimeoutMinutes minutes"
