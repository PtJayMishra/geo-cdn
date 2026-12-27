# Removes one URL, or everything with -All, from the caches of all edges. Needs the
# same CDN_ADMIN_TOKEN as the nodes. Give the URL exactly as visitors use it.
param([string]$Url, [switch]$All, [string]$Router = 'http://127.0.0.1:8080')
$ErrorActionPreference = 'Stop'
if (-not $env:CDN_ADMIN_TOKEN) { throw 'Set $env:CDN_ADMIN_TOKEN to the token that run.ps1 printed.' }
if ([bool]$Url -eq [bool]$All) { throw 'Give either -Url or -All.' }

$body = if ($All) { @{ all = $true } } else { @{ url = $Url } }
$result = Invoke-RestMethod "$Router/cache/purge" -Method Post -ContentType 'application/json' `
    -Headers @{ Authorization = "Bearer $env:CDN_ADMIN_TOKEN" } -Body ($body | ConvertTo-Json)
$result.edges | Format-Table -AutoSize
