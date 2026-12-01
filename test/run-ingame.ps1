# End-to-end in-game test: two GDs (host + client) with bots editing at the same time.
# Requires the mod built with ./build.ps1 -Test. Saves nothing (both GDs are force-closed at the end).
$gd = "C:\Program Files (x86)\Steam\steamapps\common\Geometry Dash"
Get-Process GeometryDash -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep 2
Remove-Item "$env:TEMP\livecollab-*.txt" -ErrorAction SilentlyContinue

Start-Process "$gd\GeometryDash.exe" -WorkingDirectory $gd -ArgumentList "--geode:livecollab-test=host"
Start-Sleep 15
Start-Process "$gd\GeometryDash.exe" -WorkingDirectory $gd -ArgumentList "--geode:livecollab-test=client"

$deadline = (Get-Date).AddSeconds(200)
while ((Get-Date) -lt $deadline -and (Get-ChildItem "$env:TEMP\livecollab-*.txt" -ErrorAction SilentlyContinue).Count -lt 2) { Start-Sleep 1 }
# the client still leaves the room and sweeps the camera again after the dump
Start-Sleep 16

Get-ChildItem "$gd\geode\logs" -Filter *.log | Sort-Object LastWriteTime -Descending | Select-Object -First 2 | ForEach-Object {
    "== $($_.Name)"
    Select-String -Path $_.FullName -Pattern "Live Collab\]" | ForEach-Object { $_.Line }
}
Get-Process GeometryDash -ErrorAction SilentlyContinue | Stop-Process -Force

$h = "$env:TEMP\livecollab-host.txt"; $c = "$env:TEMP\livecollab-client.txt"
if (!(Test-Path $h) -or !(Test-Path $c)) { "RESULT: missing dump (host=$(Test-Path $h) client=$(Test-Path $c))"; exit 1 }
$hl = Get-Content $h; $cl = Get-Content $c
$diff = Compare-Object $hl $cl
"RESULT: host=$($hl.Count) objects, client=$($cl.Count) objects, differences=$(@($diff).Count)"
$diff | Select-Object -First 10 | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" }
if ($diff) { exit 1 }
