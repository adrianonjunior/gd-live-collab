# Builds the mod and installs it into GD.  ./build.ps1          -> release build (for distribution)
#                                         ./build.ps1 -Test    -> includes the bot test mode
param([switch]$Test)
$ErrorActionPreference = "Stop"
$installer = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
# PATH refreshed from the registry (finds the Geode CLI even in a terminal opened before installing it)
$env:Path = "$installer;" + [Environment]::GetEnvironmentVariable("Path", "User") + ";" + [Environment]::GetEnvironmentVariable("Path", "Machine")
$vs = & "$installer\vswhere.exe" -all -products * -property installationPath |
    Where-Object { (Test-Path "$_\VC\Auxiliary\Build\vcvars64.bat") -and (Test-Path "$_\VC\Tools\MSVC") } | Select-Object -First 1
if (-not $vs) { throw "Install Visual Studio with the 'Desktop development with C++' workload" }
if (-not $env:GEODE_SDK) { $env:GEODE_SDK = [Environment]::GetEnvironmentVariable("GEODE_SDK", "User") }

# Load the MSVC environment (cl, ninja, cmake) into this session
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($matches[1])" $matches[2] }
}

Set-Location $PSScriptRoot
# short folder: MSVC fails on object paths > 250 characters
$build = "$env:USERPROFILE\.livecollab-build"
$testFlag = if ($Test) { "ON" } else { "OFF" }
cmake -S . -B $build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl "-DLIVECOLLAB_TEST=$testFlag"
if ($LASTEXITCODE) { throw "cmake configure failed" }
cmake --build $build
if ($LASTEXITCODE) { throw "build failed" }
Copy-Item "$build\livecollab.editor.geode" "$PSScriptRoot\livecollab.editor.geode" -Force
Write-Host "OK: $PSScriptRoot\livecollab.editor.geode"

if (-not $Test) {
    # package for friends: .geode + installer + readme
    Copy-Item "$PSScriptRoot\livecollab.editor.geode" "$PSScriptRoot\dist\" -Force
    $zip = "$PSScriptRoot\LiveCollab-v1.2.1.zip"
    Compress-Archive -Path "$PSScriptRoot\dist\*" -DestinationPath $zip -Force
    Write-Host "Package: $zip"
}
