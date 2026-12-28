# Configures, builds and (unless -SkipTests) tests the project with MSYS2 UCRT64.
param(
    [ValidateSet('Release', 'Debug')][string]$Config = 'Release',
    [string]$Toolchain = 'C:\msys64\ucrt64\bin',
    [switch]$SkipTests
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path "$Toolchain\g++.exe")) { throw "No g++ in $Toolchain. See README.md, 'Install the toolchain'." }

$root = Split-Path $PSScriptRoot -Parent
$build = Join-Path $root "build\$($Config.ToLower())"
# One compiler needs 0.5 to 1 GB. Running more of them than fit into memory makes
# Windows swap, which takes far longer than compiling fewer files at a time.
$freeGB = (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1MB
$jobs = [Math]::Min([Environment]::ProcessorCount, [Math]::Max(2, [Math]::Floor($freeGB / 0.7)))
# CMake refuses a build folder that belongs to sources in another place.
$fresh = @()
$cache = "$build\CMakeCache.txt"
if ((Test-Path $cache) -and -not (Select-String -Path $cache -SimpleMatch -Quiet `
        "CMAKE_HOME_DIRECTORY:INTERNAL=$("$root\backend".Replace('\', '/'))")) { $fresh = @('--fresh') }
$oldPath = $env:Path
$env:Path = "$Toolchain;$env:Path"
try {
    cmake @fresh -S $root\backend -B $build -G Ninja "-DCMAKE_BUILD_TYPE=$Config" "-DCMAKE_CXX_COMPILER=$Toolchain/g++.exe"
    if ($LASTEXITCODE) { throw 'CMake configure failed' }
    cmake --build $build -j $jobs -- -k 0  # report every error in one pass
    if ($LASTEXITCODE) { throw 'Build failed' }
    if (-not $SkipTests) {
        ctest --test-dir $build --output-on-failure -j 4
        if ($LASTEXITCODE) { throw 'Tests failed' }
    }
} finally { $env:Path = $oldPath }
