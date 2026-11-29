# Teste ponta a ponta no jogo: dois GDs (host + cliente) com bots editando ao mesmo tempo.
# Requer o mod compilado com ./build.ps1 -Test. Nao salva nada (os GDs sao fechados a forca no fim).
$gd = "C:\Program Files (x86)\Steam\steamapps\common\Geometry Dash"
Get-Process GeometryDash -ErrorAction SilentlyContinue | Stop-Process -Force
Start-Sleep 2
Remove-Item "$env:TEMP\livecollab-*.txt" -ErrorAction SilentlyContinue

Start-Process "$gd\GeometryDash.exe" -WorkingDirectory $gd -ArgumentList "--geode:livecollab-test=host"
Start-Sleep 15
Start-Process "$gd\GeometryDash.exe" -WorkingDirectory $gd -ArgumentList "--geode:livecollab-test=client"

$deadline = (Get-Date).AddSeconds(150)
while ((Get-Date) -lt $deadline -and (Get-ChildItem "$env:TEMP\livecollab-*.txt" -ErrorAction SilentlyContinue).Count -lt 2) { Start-Sleep 1 }

Get-ChildItem "$gd\geode\logs" -Filter *.log | Sort-Object LastWriteTime -Descending | Select-Object -First 2 | ForEach-Object {
    "== $($_.Name)"
    Select-String -Path $_.FullName -Pattern "Live Collab\]" | ForEach-Object { $_.Line }
}
Get-Process GeometryDash -ErrorAction SilentlyContinue | Stop-Process -Force

$h = "$env:TEMP\livecollab-host.txt"; $c = "$env:TEMP\livecollab-client.txt"
if (!(Test-Path $h) -or !(Test-Path $c)) { "RESULTADO: faltou dump (host=$(Test-Path $h) cliente=$(Test-Path $c))"; exit 1 }
$hl = Get-Content $h; $cl = Get-Content $c
$diff = Compare-Object $hl $cl
"RESULTADO: host=$($hl.Count) objetos, cliente=$($cl.Count) objetos, diferencas=$(@($diff).Count)"
$diff | Select-Object -First 10 | ForEach-Object { "$($_.SideIndicator) $($_.InputObject)" }
if ($diff) { exit 1 }
