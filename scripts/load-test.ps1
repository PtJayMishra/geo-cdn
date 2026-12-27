# Measures how fast the CDN answers on this computer, with nodes, ports and files
# of its own. Close other programs first: they distort the figures.
param(
    [double]$Seconds = 5,  # for each of the eight measurements
    [string]$Toolchain = 'C:\msys64\ucrt64\bin'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$program = Join-Path $root 'build\release\tests\cdn_load_test.exe'
if (-not (Test-Path $program)) { throw "$program not found. Run scripts\build.ps1 first." }

$oldPath = $env:Path
$env:Path = "$Toolchain;$env:Path"  # GCC runtime and OpenSSL DLLs
try { & $program --seconds $Seconds } finally { $env:Path = $oldPath }
exit $LASTEXITCODE
