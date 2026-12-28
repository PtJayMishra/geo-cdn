# Checks the CDN that docker-up.ps1 started: delivery, isolation, administration,
# and that visitors notice nothing when an edge or the origin goes away. Takes
# about a minute. It stops and restarts containers and empties the caches.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$site = 'http://127.0.0.1:8080'
$token = (Get-Content "$root\.env" | Select-String '^CDN_ADMIN_TOKEN=(.+)').Matches[0].Groups[1].Value
$script:failures = 0

function Invoke-Compose { docker compose --project-directory $root --progress quiet @args; if ($LASTEXITCODE) { throw "docker compose $args failed" } }
function Assert-That($What, [bool]$Holds) {
    if ($Holds) { Write-Host "  ok      $What" } else { Write-Host "  FAILED  $What"; $script:failures++ }
}
function Get-Page([string[]]$Options) { (curl.exe -s -k -i --http1.1 --max-time 10 @Options) -join "`n" }
function Get-Status { curl.exe -s --max-time 10 -H "Authorization: Bearer $token" "$site/cdn/status" | ConvertFrom-Json }
function Wait-Until([scriptblock]$Condition) {
    foreach ($i in 1..60) { if (& $Condition) { return $true }; Start-Sleep -Milliseconds 500 }
    return $false
}
function Test-BothEdges { @((Get-Status).edges | Where-Object healthy).Count -eq 2 }
# Sends requests one after another and returns how many failed or took over 3 s.
function Measure-Errors([int]$Count) {
    $results = 1..$Count | ForEach-Object { curl.exe -s -o NUL --max-time 10 -w '%{http_code} %{time_total}' "$site/" }
    $slowest = ($results | ForEach-Object { [double]$_.Split(' ')[1] } | Measure-Object -Maximum).Maximum
    Write-Host "          slowest of $Count requests: $slowest s"
    @($results | Where-Object { $_ -notmatch '^200 [0-2]\.' }).Count
}

try {
    Write-Host 'Delivery'
    Assert-That 'both edges are healthy' (Wait-Until { Test-BothEdges })
    curl.exe -s -X POST -H "Authorization: Bearer $token" -d '{\"all\": true}' "$site/cache/purge" | Out-Null
    $pages = 1..4 | ForEach-Object { Get-Page "$site/" }
    Assert-That 'the page is delivered' ($pages[0] -match '^HTTP/1.1 200' -and $pages[0] -match '<html')
    Assert-That 'first from the origin, then from the cache' ($pages[0] -match 'X-Cache: MISS' -and $pages[3] -match 'X-Cache: HIT')
    Assert-That 'by both edges' (($pages -join '') -match 'edge-1' -and ($pages -join '') -match 'edge-2')
    Assert-That 'over HTTPS' ((Get-Page '-k', 'https://127.0.0.1:8443/') -match '^HTTP/1.1 200')

    Write-Host 'Isolation'
    foreach ($port in 8081, 8082, 9000, 8070, 5432, 6379) {
        $published = docker ps --filter 'label=com.docker.compose.project=cdn' --format '{{.Ports}}' | Select-String ":$port->"
        Assert-That "port $port is not published" (-not $published)
    }
    Assert-That 'administration needs the token' ((Get-Page "$site/metrics") -match '^HTTP/1.1 401')
    Assert-That 'nodes do not run as root' ((Invoke-Compose exec -T router id -u) -eq '10001')
    docker compose --project-directory $root exec -T edge1 sh -c 'touch /etc/cdn/x 2>/dev/null'
    Assert-That 'the file system is read-only' ($LASTEXITCODE -ne 0)
    foreach ($node in 'router', 'edge1', 'edge2') {
        docker compose --project-directory $root exec -T $node sh -c 'touch /var/lib/cdn/check && rm /var/lib/cdn/check'
        Assert-That "$node can save its settings" ($LASTEXITCODE -eq 0)
    }

    Write-Host 'Management platform'
    $api = 'https://127.0.0.1:8090/api'
    $values = @{}
    Get-Content "$root\.env" | Where-Object { $_ -match '^(\w+)=(.*)$' } | ForEach-Object { $values[$Matches[1]] = $Matches[2] }
    $jar = New-TemporaryFile
    $form = New-TemporaryFile
    function Get-Sql([string]$Query) { Invoke-Compose exec -T postgres psql -h 127.0.0.1 -U cdn -tAc $Query }
    try {
        # In files, so that the password does not show up in the list of processes.
        [IO.File]::WriteAllText($form, (@{ email = $values.CDN_ADMIN_EMAIL; password = $values.CDN_ADMIN_PASSWORD } | ConvertTo-Json))
        Assert-That 'without a login nothing is shown' ((Get-Page "$api/users") -match '^HTTP/1.1 401')
        $login = Get-Page '-c', $jar, '-H', 'X-CDN-Request: 1', '-d', "@$form", "$api/auth/login"
        Assert-That 'the first administrator can log in' ($login -match '^HTTP/1.1 200' -and $login -match '"role":"admin"')
    } finally { Remove-Item $jar, $form }
    1..5 | ForEach-Object { Get-Page "$site/?check" } | Out-Null
    $page = Get-Page 'https://127.0.0.1:8090/edges'
    Assert-That 'the dashboard is delivered' ($page -match '^HTTP/1.1 200' -and $page -match '<div id="root">')
    Assert-That 'and does not trust foreign scripts' ($page -match "Content-Security-Policy: default-src 'none'")
    Assert-That 'requests show up in the statistics' (Wait-Until { [int](Get-Sql "SELECT coalesce(sum(requests), 0) FROM traffic_metrics WHERE node_name = 'router' AND bucket_start > now() - interval '1 minute'") -ge 5 })
    Assert-That 'and in the access log' (Wait-Until { [int](Get-Sql "SELECT count(*) FROM access_logs WHERE url LIKE '%/?check' AND node_name = 'router'") -ge 5 })
    Assert-That 'all four nodes are known' ((Get-Sql "SELECT count(DISTINCT node_name) FROM node_events WHERE kind = 'online'") -eq '4')
    Invoke-Compose stop postgres redis
    Assert-That 'visitors notice nothing without the databases' ((Measure-Errors 10) -eq 0)
    Assert-That 'the API server says that it cannot work' ((Get-Page "$api/system/health") -match '^HTTP/1.1 503')
    Invoke-Compose start postgres redis
    Assert-That 'and recovers by itself' (Wait-Until { (Get-Page "$api/system/health") -match '^HTTP/1.1 200' })

    Write-Host 'Failures'
    Invoke-Compose kill edge1
    Assert-That 'no visitor notices a killed edge' ((Measure-Errors 40) -eq 0)
    Invoke-Compose up --detach --no-build edge1
    Assert-That 'the edge is used again' (Wait-Until { Test-BothEdges })

    Invoke-Compose up --detach --no-build --force-recreate edge2
    Assert-That 'a recreated edge is found again' (Wait-Until { Test-BothEdges })

    1..4 | ForEach-Object { Get-Page "$site/" } | Out-Null
    Invoke-Compose stop origin
    Assert-That 'the caches answer without the origin' ((Measure-Errors 10) -eq 0)
    Assert-That 'other files give 502' ((Get-Page "$site/not-cached") -match '^HTTP/1.1 502')
    Invoke-Compose stop edge1
    $exit = docker inspect --format '{{.State.ExitCode}}' (docker compose --project-directory $root ps --all --quiet edge1)
    Assert-That 'an edge stops in an orderly way' ($exit -eq '0')
    Invoke-Compose start edge1
    Assert-That 'and is healthy after its restart' (Wait-Until { Test-BothEdges })
    $hits = 1..4 | ForEach-Object { Get-Page "$site/" } | Where-Object { $_ -match 'edge-1' -and $_ -match 'X-Cache: (HIT|STALE)' }
    Assert-That 'its cache survived' (@($hits).Count -gt 0)
} finally {
    Invoke-Compose up --detach --no-build --wait
}
if ($script:failures) { throw "$script:failures check(s) failed" }
Write-Host 'All checks passed.'
