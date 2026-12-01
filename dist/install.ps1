# Installs Live Collab into Geometry Dash (Steam). Called by Install.bat.
$ErrorActionPreference = "Stop"
$mod = Join-Path $PSScriptRoot "livecollab.editor.geode"

function Find-GD {
    $steam = (Get-ItemProperty "HKCU:\Software\Valve\Steam" -ErrorAction SilentlyContinue).SteamPath
    if (-not $steam) { $steam = "C:\Program Files (x86)\Steam" }
    $libs = @($steam)
    $vdf = Join-Path $steam "steamapps\libraryfolders.vdf"
    if (Test-Path $vdf) {
        Select-String -Path $vdf -Pattern '"path"\s+"(.+)"' | ForEach-Object { $libs += $_.Matches[0].Groups[1].Value -replace '\\\\', '\' }
    }
    foreach ($lib in $libs | Select-Object -Unique) {
        $p = Join-Path $lib "steamapps\common\Geometry Dash"
        if (Test-Path (Join-Path $p "GeometryDash.exe")) { return $p }
    }
    return $null
}

try {
    $gd = Find-GD
    if (-not $gd) { throw "Could not find the Steam copy of Geometry Dash on this PC." }
    if (-not (Test-Path (Join-Path $gd "Geode.dll"))) {
        Write-Host "Geode is not installed. Install it from https://geode-sdk.org and run this installer again." -ForegroundColor Yellow
        Start-Process "https://geode-sdk.org"
        exit 1
    }
    if (Get-Process GeometryDash -ErrorAction SilentlyContinue) { throw "Close Geometry Dash before installing." }
    $mods = Join-Path $gd "geode\mods"
    New-Item -ItemType Directory -Force $mods | Out-Null
    Copy-Item $mod $mods -Force
    Write-Host "Live Collab installed to: $mods" -ForegroundColor Green
    Write-Host "Open GD: Pause > Collab in the editor (host) and Create > Collab (join)."
} catch {
    Write-Host "Error: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
