# Tests whole tasks in a real browser (Microsoft Edge) against the running system. Start
# it with docker-up.ps1 first. One test stops an edge for a few seconds.
$ErrorActionPreference = 'Stop'
$folder = Join-Path (Split-Path $PSScriptRoot -Parent) 'e2e'
if (-not (Test-Path "$folder\node_modules")) {
    $env:PLAYWRIGHT_SKIP_BROWSER_DOWNLOAD = '1'
    Push-Location $folder
    try { npm install --no-audit --no-fund } finally { Pop-Location }
    if ($LASTEXITCODE) { throw 'npm install failed. Is Node.js installed?' }
}
node --test --test-reporter=spec "$folder\dashboard.test.js"
if ($LASTEXITCODE) { throw 'Browser tests failed' }
