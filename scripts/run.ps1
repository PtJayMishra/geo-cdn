# Runs nodes in this console until Ctrl+C, which every node handles by draining.
param(
    [string[]]$Nodes = @('origin', 'edge1', 'edge2', 'router'),
    [ValidateSet('Release', 'Debug')][string]$Config = 'Release',
    [string]$Toolchain = 'C:\msys64\ucrt64\bin'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$exe = Join-Path $root "build\$($Config.ToLower())\cdn_node.exe"
if (-not (Test-Path $exe)) { throw "$exe not found. Run scripts\build.ps1 first." }

# Without a token, /metrics and /cdn/status are disabled. Make one up for this run.
$ownToken = -not $env:CDN_ADMIN_TOKEN
if ($ownToken) {
    $env:CDN_ADMIN_TOKEN = [guid]::NewGuid().ToString('N')
    Write-Host 'To use scripts\status.ps1 in another window, first run there:'
    Write-Host "  `$env:CDN_ADMIN_TOKEN = '$env:CDN_ADMIN_TOKEN'"
}
if ($Nodes -contains 'router' -and -not (Test-Path "$root\certs\server.crt")) {
    & "$PSScriptRoot\make-cert.ps1" -Toolchain $Toolchain
}
$oldPath = $env:Path
$env:Path = "$Toolchain;$env:Path"  # GCC runtime, spdlog and fmt DLLs
$processes = @()
try {
    foreach ($node in $Nodes) {
        $processes += Start-Process $exe -ArgumentList '--config', "config/$node.json" `
            -WorkingDirectory $root -NoNewWindow -PassThru
    }
    $processes | Wait-Process
} finally {
    $env:Path = $oldPath
    if ($ownToken) { $env:CDN_ADMIN_TOKEN = $null }
    # After Ctrl+C the nodes are draining; only stop ones that overstay.
    $processes | Wait-Process -Timeout 15 -ErrorAction SilentlyContinue
    $processes | Where-Object { -not $_.HasExited } | Stop-Process -Force
}
