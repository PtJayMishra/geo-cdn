# Creates a self-signed certificate for local HTTPS in certs\. Browsers warn about
# it, because nobody vouches for it; use a real one for a public server.
param([string]$Toolchain = 'C:\msys64\ucrt64\bin', [switch]$Force)
$ErrorActionPreference = 'Stop'
$folder = Join-Path (Split-Path $PSScriptRoot -Parent) 'certs'
$key = Join-Path $folder 'server.key'
$certificate = Join-Path $folder 'server.crt'
if (-not $Force -and ((Test-Path $key) -or (Test-Path $certificate))) {
    throw "$folder already holds a certificate or key. Use -Force to replace them."
}
New-Item -ItemType Directory -Force $folder | Out-Null
# OpenSSL reports progress on stderr, which must not count as a failure.
$ErrorActionPreference = 'Continue'
& "$Toolchain\openssl.exe" req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -noenc `
    -days 365 -subj '/CN=localhost' -addext 'subjectAltName=DNS:localhost,IP:127.0.0.1' `
    -keyout $key -out $certificate
if ($LASTEXITCODE) { throw 'openssl failed' }
Write-Host "Created $certificate"
