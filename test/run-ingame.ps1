# End-to-end in-game test: two GDs (host + client) with bots editing, chatting, changing settings,
# using Save and Play and "next free group", while the host flips the guest to view-only for a while.
# Requires the mod built with ./build.ps1 -Test. Saves nothing (both GDs are force-closed at the end).
#
#   ./test/run-ingame.ps1                                   # empty level
#   ./test/run-ingame.ps1 -Level limbo.k4                   # a real level (file with the compressed level string)
#   ./test/run-ingame.ps1 -ClientArgs livecollab-lag=150,livecollab-jitter=100   # bad network on the guest
#   ./test/run-ingame.ps1 -ClientArgs livecollab-netfault=kill -BotSeconds 30    # connection dies mid-edit
param(
    [string]$Level = "",
    [string[]]$HostArgs = @(),
    [string[]]$ClientArgs = @(),
    [int]$BotSeconds = 20,
    [int]$Timeout = 300
)
$gd = "C:\Program Files (x86)\Steam\steamapps\common\Geometry Dash"
Get-Process GeometryDash -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep 2
Remove-Item "$env:TEMP\livecollab-host.txt", "$env:TEMP\livecollab-client.txt" -ErrorAction SilentlyContinue
$since = Get-Date

$common = @("--geode:livecollab-botseconds=$BotSeconds")
$h = @("--geode:livecollab-test=host") + $common + ($HostArgs | % { "--geode:$_" })
if ($Level) { $h += "--geode:livecollab-level=$((Resolve-Path $Level).Path)" }
$c = @("--geode:livecollab-test=client") + $common + ($ClientArgs | % { "--geode:$_" })
Start-Process "$gd\GeometryDash.exe" -WorkingDirectory $gd -ArgumentList $h
Start-Sleep 15
Start-Process "$gd\GeometryDash.exe" -WorkingDirectory $gd -ArgumentList $c

$deadline = (Get-Date).AddSeconds($Timeout)
while ((Get-Date) -lt $deadline -and (Get-ChildItem "$env:TEMP\livecollab-host.txt", "$env:TEMP\livecollab-client.txt" -ErrorAction SilentlyContinue).Count -lt 2) {
    if (-not (Get-Process GeometryDash -ErrorAction SilentlyContinue)) { break }
    Start-Sleep 1
}
# both still leave the room and sweep the camera after the dump
Start-Sleep 45

$important = "attached|snapshot|rebuil|receiving|joined|reconnect|connection|view-only|SLOT MISMATCH|next free group|Save and Play|back in the editor|left the room|diverged|batch of|without a crash|chat=|history:|fps=|ERROR|WARN"
Get-ChildItem "$gd\geode\logs" -Filter *.log | ? { $_.LastWriteTime -ge $since } | sort CreationTime | % {
    "== $($_.Name)"
    Select-String -Path $_.FullName -Pattern "Live Collab\]" | ? { $_.Line -match $important } | % { $_.Line -replace '^\S+ ', '' -replace 'gm\.gameLayer.*?\| ', '' }
}
$slots = Get-ChildItem "$gd\geode\logs" -Filter *.log | ? { $_.LastWriteTime -ge $since } | Select-String "next free group" | Measure-Object | % Count
$bad = Get-ChildItem "$gd\geode\logs" -Filter *.log | ? { $_.LastWriteTime -ge $since } | Select-String "SLOT MISMATCH" | Measure-Object | % Count
Get-Process GeometryDash -ErrorAction SilentlyContinue | Stop-Process -Force
Get-ChildItem "$gd\geode\crashlogs" -ErrorAction SilentlyContinue | ? { $_.LastWriteTime -ge $since -and $_.Name -ne 'last-crashed' } | % { "CRASH: $($_.Name)" }

$hf = "$env:TEMP\livecollab-host.txt"; $cf = "$env:TEMP\livecollab-client.txt"
"RESULT: next-free-group calls=$slots slot mismatches=$bad"
if (!(Test-Path $hf) -or !(Test-Path $cf)) { "RESULT: missing dump (host=$(Test-Path $hf) client=$(Test-Path $cf))"; exit 1 }
# keys 155/156 are a per-GD cache (color key indices): each side computes its own
$norm = { param($f) Get-Content $f | % { $_ -replace ',15[56],-?\d+', '' } }
$hl = & $norm $hf; $cl = & $norm $cf
$diff = Compare-Object $hl $cl
"RESULT: host=$($hl.Count - 1) objects, client=$($cl.Count - 1) objects, settings equal=$($hl[0] -eq $cl[0] -and $hl[0].Length -gt 10), differences=$(@($diff).Count)"
$diff | Select-Object -First 6 | ForEach-Object { "$($_.SideIndicator) $($_.InputObject.Substring(0, [math]::Min(160, $_.InputObject.Length)))" }
if ($diff -or $bad) { exit 1 }
