# Builds the image if needed, starts the CDN in containers and waits until it works.
# Stop it with: docker compose down
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$settings = Join-Path $root '.env'
function New-Secret([int]$Bytes) {
    $random = New-Object byte[] $Bytes
    [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($random)
    -join ($random | ForEach-Object { $_.ToString('x2') })
}
# Kept in a file, so that everything stays the same when containers restart. Only what
# is missing is added; existing values are never changed.
$text = if (Test-Path $settings) { [IO.File]::ReadAllText($settings) } else { '' }
$isNew = $false
foreach ($entry in @(
        @('CDN_ADMIN_TOKEN', (New-Secret 24)), @('POSTGRES_PASSWORD', (New-Secret 24)),
        @('REDIS_PASSWORD', (New-Secret 24)), @('CDN_ADMIN_EMAIL', 'admin@cdn.example'),
        @('CDN_ADMIN_PASSWORD', (New-Secret 10)), @('GRAFANA_PASSWORD', (New-Secret 10)))) {
    if ($text -match "(?m)^$($entry[0])=[^\r\n]") { continue }
    if ($text -and -not $text.EndsWith("`n")) { $text += "`n" }
    $text = ($text -replace "(?m)^$($entry[0])=\r?\n", '') + "$($entry[0])=$($entry[1])`n"
    $isNew = $true
    Write-Host "Added $($entry[0]) to .env"
}
# May be left empty on purpose, to save about 500 MB of memory.
if ($text -notmatch '(?m)^COMPOSE_PROFILES=') { $text += "COMPOSE_PROFILES=monitoring`n"; $isNew = $true }
if ($isNew) { [IO.File]::WriteAllText($settings, $text) }
# One image after the other: together their compilers need more memory than Docker has.
foreach ($service in 'origin', 'api', 'web') {
    docker compose --project-directory $root build $service
    if ($LASTEXITCODE) { throw 'Building failed' }
}
docker compose --project-directory $root up --detach --wait
if ($LASTEXITCODE) { throw 'Starting failed. "docker compose logs" shows why.' }
Write-Host 'The CDN is running: http://127.0.0.1:8080/ and https://127.0.0.1:8443/'
Write-Host 'The dashboard is running: https://localhost:8090/'
if ($text -match '(?m)^COMPOSE_PROFILES=.*monitoring') { Write-Host 'Grafana is running: http://127.0.0.1:3000/ (admin, GRAFANA_PASSWORD from .env)' }
Write-Host 'Log in with CDN_ADMIN_EMAIL and CDN_ADMIN_PASSWORD from the file .env.'
Write-Host 'For scripts\status.ps1 and scripts\purge.ps1, first run:'
Write-Host '  $env:CDN_ADMIN_TOKEN = (Get-Content .env | Select-String "^CDN_ADMIN_TOKEN=(.+)").Matches[0].Groups[1].Value'
