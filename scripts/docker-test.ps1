# Builds and tests the project under Linux, in a container. With -Sanitizer, the
# tests also stop at wrong memory access and undefined behaviour (address) or at
# races between threads (thread); that is several times slower.
param(
    [ValidateSet('none', 'address', 'thread')][string]$Sanitizer = 'none',
    [int]$Jobs = 0,          # compilers at once; 0 chooses by Docker's memory
    [string]$Filter = '.'    # regular expression for the names of the tests to run
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
docker build -q -f "$root\docker\Dockerfile" --target toolchain -t cdn-toolchain $root | Out-Null
if ($LASTEXITCODE) { throw 'Building the compiler image failed. Is Docker Desktop running?' }
if ($Jobs -lt 1) {
    $gigabytes = [long](docker info --format '{{.MemTotal}}') / 1GB
    # With sanitizers one compiler alone needs up to 2.3 GB. Too many of them have stopped
    # all of Docker before; the memory limit below keeps that inside this container.
    $jobs = if ($Sanitizer -eq 'none') { [Math]::Max(1, [Math]::Min(3, [Math]::Floor($gigabytes))) } else { 1 }
}
$type = if ($Sanitizer -eq 'none') { 'Release' } else { 'RelWithDebInfo' }
$option = if ($Sanitizer -eq 'none') { '' } else { $Sanitizer }
# The build is kept in a volume, so that the next run compiles only what changed.
# The thread sanitizer must switch off address randomisation, which Docker's
# default system call filter forbids.
$command = "cmake -S /source/backend -B /build -G Ninja -DCMAKE_BUILD_TYPE=$type -DCDN_SANITIZE=$option -DCMAKE_CXX_FLAGS_RELWITHDEBINFO='-O1 -g1 -DNDEBUG'" +
    " && cmake --build /build -j $Jobs && setarch -R ctest --test-dir /build --output-on-failure -j 4 -R '$Filter'"
docker run --rm --init --memory 3g --memory-swap 3g --security-opt seccomp=unconfined `
    -e "TSAN_OPTIONS=halt_on_error=1:second_deadlock_stack=1:suppressions=/source/backend/tests/tsan.supp" `
    -v "${root}:/source:ro" -v "cdn-build-${Sanitizer}:/build" cdn-toolchain sh -c $command
if ($LASTEXITCODE) { throw 'Build or tests failed' }
