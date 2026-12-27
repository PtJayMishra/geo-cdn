# Builds the image if needed, starts the CDN in containers and waits until it works.
# Stop it with: docker compose down
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$settings = Join-Path $root '.env'
if (-not (Test-Path $settings)) {
    # Kept in a file, so that the token stays the same when containers restart.
    $bytes = New-Object byte[] 24
    [Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
    $token = -join ($bytes | ForEach-Object { $_.ToString('x2') })
    [IO.File]::WriteAllText($settings, "CDN_ADMIN_TOKEN=$token`n")
    Write-Host "Created $settings with a new admin token."
}
docker compose --project-directory $root up --build --detach --wait
if ($LASTEXITCODE) { throw 'Starting failed. "docker compose logs" shows why.' }
Write-Host 'The CDN is running: http://127.0.0.1:8080/ and https://127.0.0.1:8443/'
Write-Host 'For scripts\status.ps1 and scripts\purge.ps1, first run:'
Write-Host '  $env:CDN_ADMIN_TOKEN = (Get-Content .env | Select-String "^CDN_ADMIN_TOKEN=(.+)").Matches[0].Groups[1].Value'
