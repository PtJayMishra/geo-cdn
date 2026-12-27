# Shows the state of the CDN as seen by the router. Needs the same
# CDN_ADMIN_TOKEN as the nodes; run.ps1 prints it if it made one up.
param([string]$Router = 'http://127.0.0.1:8080')
$ErrorActionPreference = 'Stop'
if (-not $env:CDN_ADMIN_TOKEN) { throw 'Set $env:CDN_ADMIN_TOKEN to the token that run.ps1 printed.' }

$status = Invoke-RestMethod "$Router/cdn/status" -Headers @{ Authorization = "Bearer $env:CDN_ADMIN_TOKEN" }

function Format-Row($Name, $Health, $Node) {
    $hitRate = if ($Node.cache -and $null -ne $Node.cache.hit_rate) { '{0:P0}' -f $Node.cache.hit_rate } else { '-' }
    [pscustomobject]@{
        Node = $Name; State = $Health; Requests = $Node.requests; Errors = $Node.server_errors
        'Hit rate' = $hitRate; 'Cached files' = $Node.cache.disk_entries
        'Median ms' = $Node.latency_ms.p50; 'p95 ms' = $Node.latency_ms.p95
        'Sent MB' = if ($Node) { '{0:N1}' -f ($Node.sent_bytes / 1MB) } else { $null }
    }
}
$rows = @(Format-Row $status.name 'up' $status)
foreach ($edge in $status.edges) {
    $rows += Format-Row $edge.name $(if ($edge.healthy) { 'healthy' } else { 'DOWN' }) $edge.status
}
$rows | Format-Table -AutoSize
