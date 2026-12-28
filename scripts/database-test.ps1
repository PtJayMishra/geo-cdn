# Applies all migrations to an empty PostgreSQL in a temporary container, checks
# the result, and writes the complete schema to database\schema.sql.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$name = "cdn-schema-test-$PID"
docker run --rm --detach --name $name -e POSTGRES_HOST_AUTH_METHOD=trust --network none `
    -v "${root}\database:/database:ro" postgres:18-alpine | Out-Null
if ($LASTEXITCODE) { throw 'PostgreSQL did not start. Is Docker Desktop running?' }
try {
    # Over TCP, because the server that only prepares the database does not offer it.
    docker exec $name sh -c 'for i in $(seq 60); do pg_isready -q -h 127.0.0.1 && exit 0; sleep 0.5; done; exit 1'
    if ($LASTEXITCODE) { throw 'PostgreSQL is not ready' }
    docker exec $name sh -c 'for f in /database/migrations/*.sql; do psql -q -U postgres -v ON_ERROR_STOP=1 -1 -f $f || exit 1; done'
    if ($LASTEXITCODE) { throw 'A migration failed' }
    docker exec $name psql -q -t -U postgres -o /dev/null -f /database/test.sql
    if ($LASTEXITCODE) { throw 'The schema does not behave as intended' }
    $schema = docker exec $name pg_dump -U postgres --schema-only --no-owner --no-privileges
    if ($LASTEXITCODE) { throw 'pg_dump failed' }
    # The \restrict lines hold a random key and would differ every time.
    $text = "-- Written by scripts\database-test.ps1. For reading only; change database\migrations.`n" +
        (($schema | Where-Object { $_ -notmatch '^\\(un)?restrict' }) -join "`n") + "`n"
    [IO.File]::WriteAllText("$root\database\schema.sql", $text)
} finally { docker stop --time 1 $name | Out-Null }
Write-Host 'Migrations and checks passed; database\schema.sql is up to date.'
