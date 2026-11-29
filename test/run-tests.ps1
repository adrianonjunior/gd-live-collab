# Compila e roda o autoteste (nao precisa do GD nem do Geode).
$ErrorActionPreference = "Stop"
$installer = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
$env:Path = "$installer;$env:Path"
$vs = & "$installer\vswhere.exe" -all -products * -property installationPath |
    Where-Object { Test-Path "$_\VC\Auxiliary\Build\vcvars64.bat" } | Select-Object -First 1
cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
    if ($_ -match '^([^=]+)=(.*)$') { Set-Item "env:$($matches[1])" $matches[2] }
}
$out = "$env:TEMP\livecollab-test"
New-Item -ItemType Directory -Force $out | Out-Null
cl /nologo /std:c++latest /EHsc /O2 /W3 "$PSScriptRoot\selftest.cpp" "$PSScriptRoot\..\src\net.cpp" /Fo"$out\\" /Fe"$out\selftest.exe" ws2_32.lib iphlpapi.lib
if ($LASTEXITCODE) { throw "compilacao do teste falhou" }
& "$out\selftest.exe"
if ($LASTEXITCODE) { throw "teste falhou" }
