# Compila o mod e instala no GD.  ./build.ps1          -> versao para distribuir (Release)
#                                 ./build.ps1 -Test    -> inclui o modo de teste com bots
param([switch]$Test)
$ErrorActionPreference = "Stop"
$installer = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
# PATH atualizado do registro (pega o Geode CLI mesmo num terminal aberto antes da instalacao)
$env:Path = "$installer;" + [Environment]::GetEnvironmentVariable("Path", "User") + ";" + [Environment]::GetEnvironmentVariable("Path", "Machine")
$vs = & "$installer\vswhere.exe" -all -products * -property installationPath |
    Where-Object { (Test-Path "$_\VC\Auxiliary\Build\vcvars64.bat") -and (Test-Path "$_\VC\Tools\MSVC") } | Select-Object -First 1
if (-not $vs) { throw "Instale o Visual Studio com 'Desenvolvimento para desktop com C++'" }
if (-not $env:GEODE_SDK) { $env:GEODE_SDK = [Environment]::GetEnvironmentVariable("GEODE_SDK", "User") }

# Carrega o ambiente do MSVC (cl, ninja, cmake) nesta sessao
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($matches[1])" $matches[2] }
}

Set-Location $PSScriptRoot
# pasta curta: o MSVC falha com caminhos de objeto > 250 caracteres
$build = "$env:USERPROFILE\.livecollab-build"
$testFlag = if ($Test) { "ON" } else { "OFF" }
cmake -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl "-DLIVECOLLAB_TEST=$testFlag"
if ($LASTEXITCODE) { throw "cmake configure falhou" }
cmake --build $build
if ($LASTEXITCODE) { throw "compilacao falhou" }
Copy-Item "$build\livecollab.editor.geode" "$PSScriptRoot\livecollab.editor.geode" -Force
Write-Host "OK: $PSScriptRoot\livecollab.editor.geode"

if (-not $Test) {
    # pacote para os amigos: .geode + instalador + leia-me
    Copy-Item "$PSScriptRoot\livecollab.editor.geode" "$PSScriptRoot\dist\" -Force
    $zip = "$PSScriptRoot\LiveCollab-v1.2.0.zip"
    Compress-Archive -Path "$PSScriptRoot\dist\*" -DestinationPath $zip -Force
    Write-Host "Pacote: $zip"
}
