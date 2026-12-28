# Builds the API server and tests it against a real PostgreSQL and Redis, all in
# temporary containers. With -Sanitizer as in docker-test.ps1.
param(
    [ValidateSet('none', 'address', 'thread')][string]$Sanitizer = 'none',
    [int]$Jobs = 0  # compilers at once; 0: three, or one with a sanitizer
)
$ErrorActionPreference = 'Stop'
if ($Jobs -lt 1) { $Jobs = if ($Sanitizer -eq 'none') { 3 } else { 1 } }
$root = Split-Path $PSScriptRoot -Parent
docker build -q -f "$root\docker\Dockerfile" --target toolchain -t cdn-toolchain $root | Out-Null
if ($LASTEXITCODE) { throw 'Building the compiler image failed. Is Docker Desktop running?' }
$type = if ($Sanitizer -eq 'none') { 'Release' } else { 'RelWithDebInfo' }
$option = if ($Sanitizer -eq 'none') { '' } else { $Sanitizer }
$name = "cdn-api-test-$PID"
docker network create $name | Out-Null
try {
    # Data only in memory: faster, and nothing is left behind.
    docker run --rm --detach --name "$name-db" --network $name --tmpfs /var/lib/postgresql `
        -e POSTGRES_HOST_AUTH_METHOD=trust postgres:18-alpine -c fsync=off -c max_connections=300 | Out-Null
    if ($LASTEXITCODE) { throw 'PostgreSQL did not start' }
    # Over TCP, which PostgreSQL only offers once it is completely ready.
    docker exec "$name-db" sh -c 'for i in $(seq 60); do pg_isready -q -h 127.0.0.1 && exit 0; sleep 0.5; done; exit 1'
    if ($LASTEXITCODE) { throw 'PostgreSQL is not ready' }
    docker run --rm --detach --name "$name-redis" --network $name redis:8-alpine | Out-Null
    if ($LASTEXITCODE) { throw 'Redis did not start' }
    $command = "cmake -S /source/backend -B /build -G Ninja -DCMAKE_BUILD_TYPE=$type -DCDN_SANITIZE=$option -DCMAKE_CXX_FLAGS_RELWITHDEBINFO='-O1 -g1 -DNDEBUG'" +
        " && cmake --build /build -j $Jobs --target cdn_api cdn_api_tests" +
        " && setarch -R ctest --test-dir /build --output-on-failure -j 4 -L api"
    docker run --rm --init --memory 3g --memory-swap 3g --network $name --security-opt seccomp=unconfined `
        -e "TEST_DATABASE_URL=postgresql://postgres@$name-db:5432" -e "TEST_REDIS_HOST=$name-redis" `
        -e "TSAN_OPTIONS=halt_on_error=1:suppressions=/source/backend/tests/tsan.supp" `
        -v "${root}:/source:ro" -v "cdn-build-${Sanitizer}:/build" cdn-toolchain sh -c $command
    if ($LASTEXITCODE) { throw 'Build or tests failed' }
} finally {
    docker stop --time 1 "$name-db" "$name-redis" 2>$null | Out-Null
    docker network rm $name | Out-Null
}
