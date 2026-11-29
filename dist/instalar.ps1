# Instala o Live Collab no Geometry Dash (Steam). Chamado pelo Instalar.bat.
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
    if (-not $gd) { throw "Nao achei o Geometry Dash da Steam neste PC." }
    if (-not (Test-Path (Join-Path $gd "Geode.dll"))) {
        Write-Host "O Geode nao esta instalado. Instale em https://geode-sdk.org e rode este instalador de novo." -ForegroundColor Yellow
        Start-Process "https://geode-sdk.org"
        exit 1
    }
    if (Get-Process GeometryDash -ErrorAction SilentlyContinue) { throw "Feche o Geometry Dash antes de instalar." }
    $mods = Join-Path $gd "geode\mods"
    New-Item -ItemType Directory -Force $mods | Out-Null
    Copy-Item $mod $mods -Force
    Write-Host "Live Collab instalado em: $mods" -ForegroundColor Green
    Write-Host "Abra o GD: botao 'Collab' no editor (hospedar) e na tela Criar (entrar)."
} catch {
    Write-Host "Erro: $($_.Exception.Message)" -ForegroundColor Red
    exit 1
}
