# Project progress

What has been built in each phase, and how to run the project as it stands.
Updated at the end of every phase.

**CDN engine**

| Phase | Topic | Status |
|---|---|---|
| 1 | Project setup and HTTP server | Done |
| 2 | Origin server | Done |
| 3 | Edge server | Done |
| 4 | Caching engine | Done |
| 5 | CDN router | Done |
| 6 | Reverse proxy | Done |
| 7 | Monitoring | Done |
| 8 | Advanced features | Done |
| 9 | Testing | Done |
| 10 | Docker deployment | Done |

**Management platform** (web dashboard, API server, database), planned in
[docs/platform/plan.md](docs/platform/plan.md)

| Phase | Topic | Status |
|---|---|---|
| P1 | Plan, architecture, database schema, API contract | Done |
| P2 | New folder layout | Done |
| P3 | Engine: change settings while running, weights, several origins, logs | Done |
| P4 | API server: login, roles, database, Redis | Done |
| P5 | API for edges, origins, cache, routing, analytics, logs | Done |
| P6 | Frontend: layout, login, protected pages | Done |
| P7 | Dashboard and analytics | Done |
| P8 | Edges and origins | Done |
| P9 | Cache, load balancer, configuration | Done |
| P10 | Logs and settings | Done |
| P11 | Live updates | Done |
| P12 | Prometheus, Grafana, security review | Done |
| P13 | Deployment of everything with Docker | Done |
| P14 | System and load tests | Done |

**The dashboard:** start everything with `scripts\docker-up.ps1` and open
<https://localhost:8090/>. The login is `CDN_ADMIN_EMAIL` with `CDN_ADMIN_PASSWORD` from
the file `.env`.

**What works today:** the origin serves a real website from the `content` folder,
and both edges deliver the same website. They fetch each file from the origin once
and then answer from their cache in memory and on disk. The router
watches the edges and passes every request through a healthy one, so visitors need
only its address.

## How to run it

### With Docker

Needs only Docker Desktop, running. From the project folder:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\docker-up.ps1      # build, start, wait until healthy
powershell -ExecutionPolicy Bypass -File scripts\docker-check.ps1   # 35 checks, half a minute
docker compose logs -f                                              # what the nodes print
docker compose down                                                 # stop; caches are kept
```

The addresses of the CDN are the same as below, but only the router (8080, 8443) can be
reached. The dashboard is at <https://localhost:8090/> and Grafana at
<http://127.0.0.1:3000/> (user `admin`, `GRAFANA_PASSWORD` from `.env`). Browsers warn about
the certificate, because it is self-signed.
The first start creates `.env` with a new admin token. Stop `run.ps1` first: both use
the same ports.

### Without Docker

All commands are for PowerShell, from the project folder.

**1. Install the tools (once).** Skip this if `C:\msys64\ucrt64\bin\g++.exe`
exists. Otherwise follow "Install the toolchain" in [README.md](README.md).

**2. Build and test.**

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

Expected near the end: `100% tests passed out of 172`.

**3. Start all four nodes.** Leave this window open; Ctrl+C stops everything.

```powershell
powershell -ExecutionPolicy Bypass -File scripts\run.ps1
```

**4. Try it.** Open <http://127.0.0.1:8080/> (the router) in a browser, or
<https://127.0.0.1:8443/> for HTTPS. The browser warns about the certificate,
because `run.ps1` made it itself; for a local test that is fine. The page should say
"HTML, CSS, JavaScript and SVG all loaded." Or, in a second terminal:

```powershell
curl.exe -i http://127.0.0.1:9000/                   # 200 and the page, from the origin
curl.exe -i http://127.0.0.1:8081/                   # the same through edge 1; note the Via header
curl.exe -i http://127.0.0.1:8081/                   # again: X-Cache: HIT, without asking the origin
curl.exe -i http://127.0.0.1:8082/                   # edge 2 has a cache of its own: MISS
curl.exe -I http://127.0.0.1:9000/css/style.css      # headers only
curl.exe -i http://127.0.0.1:9000/missing            # 404
curl.exe -i --path-as-is http://127.0.0.1:9000/../README.md   # 400, blocked
curl.exe http://127.0.0.1:8081/health                # edge 1
curl.exe http://127.0.0.1:8080/health                # router
curl.exe -i http://127.0.0.1:8080/                   # the page; repeat it and the edge in Via alternates
```

**5. See how it is doing.** `run.ps1` prints a line that sets `CDN_ADMIN_TOKEN`.
Run that line in the second terminal, then:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\status.ps1
```

**6. Clear the caches** after changing a file, with the token set as above:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\purge.ps1 -Url http://127.0.0.1:8080/
powershell -ExecutionPolicy Bypass -File scripts\purge.ps1 -All
```

**7. Measure the speed** (optional, about a minute; stop other programs first):

```powershell
powershell -ExecutionPolicy Bypass -File scripts\load-test.ps1
```

To serve your own files, put them in `content`, or change `origin.root` in
`config/origin.json` and restart. New files in `content` need no restart.

| Node | Address | Configuration | Log |
|---|---|---|---|
| Origin | `127.0.0.1:9000` | `config/origin.json` | `logs/origin.log` |
| Edge 1 | `127.0.0.1:8081` | `config/edge1.json` | `logs/edge-1.log` |
| Edge 2 | `127.0.0.1:8082` | `config/edge2.json` | `logs/edge-2.log` |
| Router | `127.0.0.1:8080` | `config/router.json` | `logs/router.log` |

### If something goes wrong

| Message | Cause and fix |
|---|---|
| `No g++ in ...` | The tools are not installed; see step 1 |
| `cdn_node.exe not found` | Build first; see step 2 |
| `fatal: bind: Only one usage of each socket address` | That port is in use. Stop the other program or change `server.port` |
| `{"error":"origin unavailable"}` (502) from an edge | The origin is not running, or `upstream` in the edge configuration is wrong |
| An edge still shows an old file | It is cached for up to `origin.cache_control` (60 s). Use `scripts\purge.ps1` to remove it at once |
| The router answers 503, or 502 "edge unavailable" | No edge is healthy or reachable. `logs/router.log` says why |
| `401` or `403` from `/metrics` or `/cdn/status` | The token is wrong, or the node was started without `CDN_ADMIN_TOKEN` |
| `429 Too Many Requests` | More than 200 requests a second from one address. Change `router.rate_limit` in `config/router.json`; 0 switches it off |
| Connections are closed at once | More than 250 connections from one address. Change `max_connections_per_client` in `config/router.json`; 0 switches it off |
| `cannot use certificate` | Run `scripts\make-cert.ps1`, or remove `server.tls` from the configuration |
| `Permission denied` while linking | Nodes are still running. Stop them, then build |
| `origin.root is not a directory` | Start from the project folder, or correct `origin.root` |

## Phase 1: Project setup and HTTP server

**Goal:** a foundation that every node shares.

- CMake build, dependencies, configuration files, and build and run scripts.
- One program, `cdn_node`. Its configuration file decides whether it is an
  origin, an edge or a router.
- An asynchronous HTTP/1.1 server: a few threads handle many connections, with
  keep-alive, size limits, timeouts and a connection limit.
- Malformed requests are refused, and errors never reveal internal details.
- Ctrl+C finishes requests in progress before exiting.
- `GET /health` on every node.

| Main files | Purpose |
|---|---|
| `backend/src/main.cpp` | Starts a node from its configuration |
| `backend/src/common/config.cpp` | Reads and validates configuration |
| `backend/src/network/http_server.cpp` | Connections, limits, timeouts, shutdown |
| `backend/src/network/endpoint_dispatcher.cpp` | Chooses the handler for a request |
| `backend/src/monitoring/health.cpp` | `/health` |

## Phase 2: Origin server

**Goal:** serve static files correctly and safely.

- GET and HEAD for any file under a configurable folder; `index.html` for
  folders; a redirect that adds a missing trailing slash.
- The content type is chosen from the file extension.
- `ETag` and `Last-Modified` on every file. A client that already has the
  current version gets `304 Not Modified` instead of the file. Edges will use
  this to refresh their caches cheaply.
- `Cache-Control` is configurable with `origin.cache_control`.
- Files are streamed in 64 KiB pieces, so a large video does not fill memory.
- Files can be replaced while someone is downloading them.
- Path traversal, links leading outside the folder, and hidden files such as
  `.env` are all blocked.
- Changed from Phase 1: the write timeout now measures lack of progress. It used
  to cover the whole response, which would have cut off large downloads.

| Main files | Purpose |
|---|---|
| `backend/src/origin/static_file_handler.cpp` | Finds, checks and sends files |
| `backend/src/origin/url_path.cpp` | Turns a URL into a safe relative path |
| `backend/src/origin/mime_types.cpp` | Extension to content type |
| `backend/src/common/http_date.cpp` | HTTP date format |
| `content/` | Demo website |

**Known limits:** range requests (seeking in videos) and compression come in
Phase 8. File reads block an I/O thread briefly, which is fine for local disks
but not for slow network drives.

## Phase 3: Edge server

**Goal:** edges that deliver the origin's content.

- An edge answers `/health` itself and fetches everything else from the origin
  set in the `upstream` section of its configuration.
- Bodies are passed on as they arrive, so a large video does not fill memory. A
  slow client slows the download from the origin instead.
- Connections to the origin are kept open and reused. If the origin closed one in
  the meantime, a GET or HEAD is retried once on a new connection.
- Headers that concern a single connection are removed. `Via` and
  `X-Forwarded-For` are added.
- An unreachable or faulty origin gives `502`, a slow one `504`. The edge
  recovers by itself when the origin returns.
- If the origin fails in the middle of a body, the client's connection is closed,
  so an incomplete file is not mistaken for a complete one.
- Changed for all nodes: `name` may contain only letters, digits, `-`, `_` and
  `.`, because edges send it in a header.

| Main files | Purpose |
|---|---|
| `backend/src/edge/edge_handler.cpp` | Turns a client request into an origin request and back |
| `backend/src/network/upstream_client.cpp` | HTTP client with connection reuse and timeouts |
| `backend/src/network/forwarding.cpp` | Which headers may be passed on |

**Known limits:** an HTTP/1.0 client cannot
detect an incomplete body if the origin did not announce its length.

## Phase 4: Caching engine

**Goal:** repeat requests are answered without the origin.

- Two tiers in every edge: memory (64 MiB) in front of disk (1 GiB, in
  `cache-data`). Each drops what was used least recently when it is full. The disk
  tier survives restarts, and damaged files are detected and dropped.
- The origin decides what is stored and for how long, with `Cache-Control` or
  `Expires`. Responses marked `no-store` or `private`, those that set a cookie,
  and those that state no lifetime are never stored.
- An expired file is checked with the origin. If it has not changed, the origin
  answers `304` and the stored copy is used again.
- When many clients ask for the same missing file at once, the origin is asked
  only once.
- If the origin fails, an expired copy is served for up to one more hour
  (`stale_if_error_ms`), unless the origin forbade that with `must-revalidate`.
- A successful POST, PUT or DELETE removes the stored copy of that URL.
- All of this is set in the `cache` section of the edge configuration.

Every edge response says in `X-Cache` where it came from:

| X-Cache | Meaning |
|---|---|
| `HIT` | From the cache |
| `MISS` | Fetched from the origin |
| `REVALIDATED` | From the cache, after the origin confirmed it has not changed |
| `STALE` | Expired copy, because the origin failed |
| `BYPASS` | Never cached: other methods, or a request with `Authorization` |

| Main files | Purpose |
|---|---|
| `backend/src/cache/cache_policy.cpp` | What may be stored, and for how long |
| `backend/src/cache/cache_store.cpp` | Memory tier in front of the disk tier |
| `backend/src/cache/disk_cache.cpp` | Files, checksums, clean-up at start |
| `backend/include/cache/single_flight.hpp` | One origin request for many clients |
| `backend/src/edge/edge_handler.cpp` | Puts the pieces together |

**Known limits:** files over 16 MiB (`max_object_bytes`) are passed through but not
cached. Files that can be cached are fetched completely before the first byte is
sent. Only one variant per URL is kept when the origin uses `Vary`. Reloading the
page in a browser does not force a new copy; `scripts\purge.ps1` (Phase 8) does.

## Phase 5: CDN router

**Goal:** one address for visitors, which sends them to an edge that works.

- The router asks every edge for `/health` once a second. After three failures in
  a row it stops using that edge, and after two successes it uses it again, so a
  single lost probe changes nothing. Changes are written to the log.
- Two ways to choose an edge, set with `router.strategy`: `round_robin` takes
  turns; `least_connections` prefers the edge with the fewest requests in progress.
- If no edge is healthy the answer is `503`. (Requests were redirected to the
  chosen edge in this phase; Phase 6 passes them through instead.)
- Edges are listed in the `router` section of `config/router.json`.
- Changed for all nodes: successful `/health` requests are logged only at level
  `debug`, because there is now one every second.

| Main files | Purpose |
|---|---|
| `backend/src/router/health_checker.cpp` | Probes the edges |
| `backend/src/router/edge.cpp` | Decides when an edge counts as healthy |
| `backend/src/router/load_balancer.cpp` | Chooses an edge |

The limits of redirecting are gone since Phase 6.

## Phase 6: Reverse proxy

**Goal:** visitors talk only to the router, and do not notice when an edge fails.

- The router fetches the response from the chosen edge and passes it on as it
  arrives, over connections that are kept open and reused.
- If an edge cannot be reached, the request goes to another one. If an edge fails
  after it received the request, only GET and HEAD are repeated, because repeating
  a POST could do something twice.
- A failed connection counts like a failed health probe, so a dead edge is taken
  out of use sooner when there is traffic.
- `least_connections` now works: a request counts until its last byte is sent.
- `502` means that no edge could answer, `503` that none is healthy, and `504`
  that an edge took too long.
- Timeouts are set in `router.proxy` in `config/router.json`.

| Main files | Purpose |
|---|---|
| `backend/src/proxy/proxy_handler.cpp` | Chooses, forwards, and tries again |
| `backend/src/network/forwarding.cpp` | Forwarding rules, now shared by router and edges |

**Known limits:** each edge caches separately, so a file is fetched from the origin
once per edge. If an edge fails in the middle of a body, the visitor's download is
cut off and must be started again.

## Phase 7: Monitoring

**Goal:** see what the CDN is doing and how well.

- `GET /metrics` on every node, in the format of Prometheus, a widely used
  monitoring system: requests by status class, response times, bytes sent, cache
  results and size, origin requests, and the health and load of each edge.
- `GET /cdn/status` on every node, a JSON summary with the cache hit rate and the
  median, 95th and 99th percentile of the response time. The router includes the
  status of every healthy edge.
- `scripts\status.ps1` shows the router's summary as a table.
- Both addresses need the header `Authorization: Bearer <token>`. The token comes
  from the environment variable `CDN_ADMIN_TOKEN`, at least 16 characters and the
  same for all nodes. Without it they are switched off. `run.ps1` makes up a token
  for each run unless one is set.
- `/health`, `/metrics` and `/cdn/status` are not counted as requests.

| Main files | Purpose |
|---|---|
| `backend/src/monitoring/server_stats.cpp` | Counters and response times |
| `backend/src/monitoring/admin.cpp` | `/metrics`, `/cdn/status` and the token check |
| `scripts/status.ps1` | The status as a table |

**Known limits:** counters start at zero when a node restarts. Percentiles are
estimates from a histogram. A response time includes sending the whole body, so
slow clients raise it. Requests refused as malformed are not counted. The router's
summary does not include the origin; ask it directly on port 9000.

## Phase 8: Advanced features

**HTTPS.** Any node can offer HTTPS on a second port, set with `server.tls`. The
router does so on port 8443, with TLS 1.2 or later. `run.ps1` creates a
self-signed certificate in `certs` if there is none; a public server needs a real
one. Nodes still talk to each other over plain HTTP.

**Compression.** An edge stores text files, such as HTML, CSS, JavaScript, JSON and
SVG, in up to three forms: plain, gzip and Brotli. Each client gets the best one it
accepts. The work is done once, when the file enters the cache.

**Range requests.** Clients can ask for a part of a file, for example to seek in a
video or to resume a download. Edges answer from their cache, and the origin
answers for files that are too large to be cached.

**Rate limiting.** The router allows each address 200 requests a second, and up to
400 at once after a pause. Beyond that it answers `429`. Set with
`router.rate_limit`.

**Clearing the cache.** `POST /cache/purge` on the router removes one URL or
everything from all edges, and reports any edge it could not reach. It needs the
admin token. `scripts\purge.ps1` does it for you.

| Main files | Purpose |
|---|---|
| `backend/src/network/tls.cpp`, `backend/src/network/http_server.cpp` | HTTPS |
| `backend/src/cache/compression.cpp` | gzip and Brotli, and which one a client gets |
| `backend/src/network/range.cpp` | Which part of a file was asked for |
| `backend/src/router/rate_limiter.cpp` | Requests per address |
| `backend/src/monitoring/purge.cpp` | Clearing the caches |

**Known limits:** only cached files from 512 bytes to 4 MiB are compressed. A
request for several ranges at once gets the whole file. The URL to clear must be
given as visitors use it, so `http://...:8080/` and `https://...:8443/` are cleared
separately. An edge that is down during a purge keeps its old files on disk. A new
certificate is only used after a restart. HTTP/2 is not supported.

## Phase 9: Testing

**Goal:** test the finished system, not only its parts, and fix what turns up.
Earlier phases already had tests of their own.

- **System tests** start the real program with the shipped configuration files.
  They kill nodes without warning, restart them, stop them during a download, and
  check that visitors notice nothing and the cache is never damaged.
- **Fuzz tests** feed damaged input to everything that reads data from outside:
  addresses, headers, configuration files, cache files, whole requests, and
  responses from a broken origin. A normal run uses about 650,000 inputs;
  `CDN_FUZZ_SEED` and `CDN_FUZZ_ROUNDS` ask for others and for more.
- **A load test**, `scripts\load-test.ps1`, measures the speed.
- Debug builds now stop at any misuse of the C++ standard library.

**Problems found and fixed:**

| Problem | Now |
|---|---|
| Requests for many different large files at once could use up all memory of an edge | All response bodies share one limit; beyond it, files are passed on without being stored |
| After many new files, an edge needed half a minute to stop | It gives up saving files after two seconds |
| Many new large pages at once made everybody wait for compression | Pages are sent uncompressed while the queue is long |
| One visitor could open all 10,000 connections | The router allows 250 per address |
| Clients that ask before they send a body (`Expect: 100-continue`) had to wait | They are answered at once |
| A GET request with a body could have put a manipulated page into the cache | Such requests are never cached |
| An unchanged file was written to disk again each time it was confirmed | Only when the saved copy is getting old |
| With hundreds of visitors at once, nodes kept closing and opening connections to each other, which would use up the ports of the computer within a minute | They keep up to 1,000 of them open |

**Speed** on this computer (Intel i5-11300H, 8 GB, Windows 11), with the visitors
simulated on the same machine:

```
                                             visitors requests/s    MB/s median ms   p95 ms   p99 ms  errors
origin directly, 1 KB                              64       7014       7      8.78    11.31    12.43       0
edge directly, 1 KB, cached                        64      29184      30      2.02     2.94     4.14       0
router, 1 KB, cached                               64      12614      13      4.71     7.47     9.21       0
router, 1 KB, cached, single visitor                1       5372       6      0.17     0.26     0.33       0
router, 1 KB, cached, HTTPS                        64      10293      11      6.07     8.54     9.99       0
router, 100 KB, cached                             64       5726     586     10.57    15.10    16.92       0
router, 4 MB, cached                               16        258    1082     60.12    73.19   116.02       0
router, 1 KB, never cached before                  64       2200       2     28.50    39.01    52.51       0

Most memory used, and time to stop afterwards:
  origin      14 MB     0.0 s
  edge1       53 MB     2.1 s
  edge2       53 MB     2.0 s
  router      29 MB     0.0 s
```

| Main files | Purpose |
|---|---|
| `backend/tests/system_test.cpp` | System tests |
| `backend/tests/cluster.cpp` | Runs all nodes as separate processes |
| `backend/tests/fuzz_test.cpp` | Fuzz tests |
| `backend/tests/load_test.cpp` | Load test |
| `backend/include/cache/memory_budget.hpp` | The limit for response bodies |

**Known limits:** the load test shares the processor with the nodes, so real
servers would be faster. The tools that search for races between threads and for
wrong memory access are not part of this Windows toolchain; they can be used under
Linux in Phase 10.

## Phase 10: Docker deployment

**Goal:** start the whole CDN with one command, on any computer with Docker.

- One image for all nodes, 142 MB; `compose.yaml` starts origin, two edges and router.
- Only the router can be reached, and only from this computer unless `CDN_BIND` in
  `.env` says otherwise. Edges and origin have a network without a way out.
- Nodes run without root rights, on a read-only file system, with memory limits.
- Caches survive a new container. `content` is used directly, so changes show up
  without a new build.
- For a real certificate, set `CDN_CERTS` in `.env` to a folder with `server.crt` and
  `server.key`, readable for user 10001.
- The project now also builds and passes its tests under Linux:
  `scripts\docker-test.ps1`, with `-Sanitizer address` or `thread` to search for memory
  errors or races between threads.

**Problems found and fixed:**

| Problem | Now |
|---|---|
| After an edge died, visitors waited up to 7.6 s, because Docker takes long to say that a name is gone and nothing limited the wait | Known addresses are used at once and refreshed in the background. The slowest request took 1.0 s |
| If a name stood for several addresses and the first did not answer, it used up the whole connect timeout. `localhost` on Windows is such a name | Each address gets a share of the time, and the one that worked last is tried first |
| A test under Linux could read the output of the previous process | The file is emptied first |

| Test run | Result |
|---|---|
| Linux | 145 of 145 passed |
| Linux, memory errors and undefined behaviour | 145 of 145 passed, nothing found |
| Checks of the running containers | 30 of 30 passed, including those added in P3 and P4 |
| Linux, races between threads | 145 of 145 passed, after one false alarm about OpenSSL was removed |
| Windows | 144 of 145 passed; the failure led to the second problem above. After the fix, the 43 tests of proxy and edge passed six times |

| Main files | Purpose |
|---|---|
| `compose.yaml`, `docker/Dockerfile` | Containers and image |
| `docker/config/` | Configuration of the nodes in containers |
| `scripts/docker-up.ps1`, `docker-check.ps1`, `docker-test.ps1` | Start, check, test |

**Known limits:** with Docker Desktop, all visitors seem to come from one address, so
they share one rate limit. On a Linux server this is not so, except for visitors on
the server itself.

## Phase P1: Architecture of the management platform

**Goal:** decide how dashboard, API server and CDN work together before writing them.

- [docs/platform/plan.md](docs/platform/plan.md): what the engine lacks, 14 phases with
  a checklist, open questions, risks.
- [docs/platform/architecture.md](docs/platform/architecture.md): parts, data flow,
  security, folders.
- `database/migrations/0001_initial.sql`: 18 tables, with roles and permissions.
  `database/schema.sql` shows the result.
- [docs/platform/openapi.yaml](docs/platform/openapi.yaml): 65 operations, including all
  41 that were asked for. The frontend's types will be generated from it.

The database is tested against a real PostgreSQL in a temporary container:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\database-test.ps1
```

**Known limits:** this is design. Neither the API server nor a page exists yet.

## Phase P2: Project layout

**Goal:** room for the frontend and the API server next to the engine.

- The engine is now in `backend`: `CMakeLists.txt`, `include`, `src` and `tests`. The
  move itself changed no file; checksums before and after were compared.
- Scripts, Docker files and documents use the new places. **All commands stay the same.**
- `.env.example` explains the settings for Docker.
- `frontend` and `monitoring` appear with their first content, in P6 and P12, rather
  than as empty folders now.

| Folder | Content |
|---|---|
| `backend/` | CDN engine in C++; from P4 also the API server |
| `database/` | Migrations and their test |
| `config/`, `content/` | Settings of the nodes, demo website |
| `docker/`, `compose.yaml` | Containers |
| `docs/` | Architecture of the engine; `docs/platform` for the platform |
| `scripts/` | Everything you run |

## Phase P3: Engine for remote control

**Goal:** everything a dashboard needs from the nodes. In progress.

- [x] **1. Observation.** `GET /cdn/logs` gives out the last 10,000 log entries, each
  with a number, so that a collector notices when it missed some. `/cdn/status` adds
  processor time, memory, and counters by status and response time.
- [x] **2. Cache by URL.** `GET /cdn/cache/objects` on an edge lists cached files, and
  `/cache/purge` accepts `{"path": "/images/"}` for everything below a path.
- [x] **3. Router settings while running.** `PUT /cdn/config` replaces edges, weights,
  strategy, health check, rate limit and delivery rules (domains, methods, response
  headers, redirect to HTTPS). No request is interrupted.
- [x] **4. Edge settings while running.** `PUT /cdn/config` on an edge sets:
  - several origins in order of preference. If one cannot be reached or answers 502, 503
    or 504, the next is asked, and the failed one is left alone for 5 seconds;
  - cache rules by path: how long edges and browsers keep a file, or not at all. What
    the origin marks `no-store` or `private`, or sends with a cookie, is never stored;
  - a lifetime for files whose origin states none;
  - compression, and the sizes of the cache in memory and on disk.

| Test run | Result |
|---|---|
| Linux, all steps | 172 of 172 passed; the 41 edge and cache tests also 20 times in a row. Again with the code of P4: all passed |
| Windows, steps 1 to 3 | 164 of 164 passed |
| Windows, all steps | 171 of 172 passed; the test that failed deleted a folder while the cache still wrote into it. Corrected, then 60 runs of that group without a failure |
| Containers | All checks passed |
| Memory errors, races between threads | 204 of 204 passed in both runs, after a fault in the router was fixed (see P14) |

**Try it** with the CDN running and the token set as in step 5 of "Without Docker":

```powershell
$auth = @{ Authorization = "Bearer $env:CDN_ADMIN_TOKEN" }
(Invoke-RestMethod http://127.0.0.1:8080/cdn/logs?limit=5 -Headers $auth).entries
Invoke-RestMethod http://127.0.0.1:8080/cache/purge -Method Post -Headers $auth -Body '{"path": "/css/"}'
```

How settings travel:

- They come with a version number. A node refuses an older version (409) and invalid
  settings (422, with the reason), and then keeps what it has.
- It saves them in `state_file` (`state/<node>.json`, in Docker a volume) and starts with
  them next time. **From then on they count, not the `router`, `upstream` and `cache`
  sections of the configuration file.** Delete the state file to go back to it.
- An edge in maintenance or disabled finishes its requests and gets no new ones.

| Main files | Purpose |
|---|---|
| `backend/src/monitoring/log_buffer.cpp`, `process_usage.cpp`, `objects.cpp` | Logs, processor and memory, cached files |
| `backend/src/control/runtime_config.cpp` | Receiving, checking and keeping settings |
| `backend/src/router/edge_pool.cpp` | Edges and settings that can be replaced |
| `backend/src/router/delivery.cpp` | Domains, methods, redirect to HTTPS |
| `backend/src/edge/edge_control.cpp` | Origins with fallback, settings of an edge |

**Known limits:** new cache times apply to files that are fetched from then on; clear the
cache to apply them at once. After a timeout the same request does not try another
origin, only the next one does. Files too large for the cache keep the origin's
`Cache-Control`, whatever a rule says about browsers.

**Changed for users of the CDN:** caches on disk start empty once, because the files now
contain the URL. Paths beginning with `/cdn/` belong to the nodes and cannot be used for a
website.

## Phase P4: API server

**Goal:** the program `cdn_api`, which the dashboard talks to. In progress.

- [x] **1. Accounts:** 21 of the 65 operations of the API.
  - The database is set up and updated by the server itself at every start.
  - Login, logout, own profile, change of password, registration (off by default).
  - Users and roles, links for a new password, API keys with limited rights, audit log.
  - Passwords are stored with Argon2id. After 5 failed logins an account is blocked for
    15 minutes, an address after 20.
- [x] **2. Collector:** asks every node for its counters and new log entries every 5
  seconds.
  - Stores requests, bytes, response times, cache results, processor and memory use per
    10 seconds, and adds them up to minutes and hours.
  - Stores access and error logs, each entry once, and says so if a node logged faster
    than it could be collected. Logs are deleted after 7 days (`LOG_KEEP_DAYS`).
  - Notes when a node goes offline and comes back.
- [x] **3. Docker:** API server, PostgreSQL and Redis start with the CDN. Visitors notice
  nothing if they fail.

**Test it** against a real PostgreSQL and Redis in temporary containers. The first run
compiles for several minutes:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\api-test.ps1
```

| Test run | Result |
|---|---|
| Linux | 22 of 22 passed |
| Running containers, as part of `docker-check.ps1` | 8 of 8 passed |
| Linux, memory errors and races between threads | Passed, see P14 |

| Main files | Purpose |
|---|---|
| `backend/src/api_main.cpp` | Starts the API server; settings come from the environment |
| `backend/src/api/router.cpp` | Finds the route, checks who asks, turns results and errors into JSON |
| `backend/src/api/account_routes.cpp`, `administration_routes.cpp` | The operations |
| `backend/src/control/collector.cpp` | Metrics and logs |
| `backend/src/security/` | Passwords, sessions, login limits |
| `backend/src/database/` | PostgreSQL, Redis, migrations |

The API server is only built under Linux, that is, in Docker. The nodes can still be built
on Windows without PostgreSQL and Redis.

**Problem found and fixed:** a restart of a node was recognised by its uptime. After a
computer had slept, all nodes would have looked restarted, and all their requests would
have been counted again. Nodes now report a number that changes with every start.

**Known limits:** what happens while the API server is not running is missing from the
statistics; access logs of that time are fetched later, as far as the nodes still have
them (the last 10,000 entries). After a restart of Redis everybody has to log in again.

**Not included yet:** "forgot password" by e-mail. Until there is a mail server, the
address answers 503 and an administrator creates a link for the user.

## Phase P5: API for operation

**Goal:** everything the pages of the dashboard need. 64 of the 65 operations of the API
exist now; the last one, the live connection, comes in P11.

- **Edges and origins:** add, change, remove, maintenance, state with reasons, test of the
  connection to an origin. The last enabled one cannot be removed.
- **Routing, cache, configuration:** all settings that nodes can change while running. If two
  people change the same settings, the second one is told instead of overwriting the first.
- **Purges** by URL, path or everything. An edge that is down gets them after its return.
- **Analytics** for any period: requests, bytes, response times with percentiles, errors,
  cache results, share of each edge. A gap in the data is shown as a gap, not as zero.
- **Logs** with search, filters and pages.
- A **reconciler** brings every node to the latest settings, also one that was away or has
  lost them. In a trial, changes reached visitors in less than 0.1 seconds.

From the first start of this version, **the settings in the database count**, not the
configuration files of router and edges. The first version in the database equals the
shipped files. Change settings through the API from now on.

| Test run | Result |
|---|---|
| Linux, with PostgreSQL and Redis | 31 of 31 passed |
| Answers of the running server compared with the contract | 92 answers of 45 operations, no difference |
| Running containers | 30 of 30 checks passed |
| Memory errors, races between threads | Passed, after a fault was fixed (see P14) |

```powershell
powershell -ExecutionPolicy Bypass -File scripts\contract-test.ps1   # with the containers running
```

| Main files | Purpose |
|---|---|
| `backend/src/control/reconciler.cpp`, `desired_state.cpp` | Settings and purges on their way to the nodes |
| `backend/src/api/infrastructure_routes.cpp` | Edges, origins, routing, configuration |
| `backend/src/api/cache_routes.cpp`, `analytics_routes.cpp`, `log_routes.cpp` | The other operations |
| `backend/tests/contract_test.py` | Comparison with `docs/platform/openapi.yaml` |

**Known limits:** adding an edge registers a node that is already running; it is not started.
The admin token is sent to it, so only add servers of your own.

## Phases P6 to P11: Dashboard

**Goal:** run the CDN from a browser. All figures come from the API; where there is no
measurement, the pages show a dash, never a zero.

| Page | What it does |
|---|---|
| Overview | The way of the requests as a live diagram: visitors, edges, origins. Key figures and charts |
| Analytics | Requests, response times, bandwidth, errors, status codes and shares, for any period and each edge |
| Edges | Add, change, maintenance, remove; details with charts and events |
| Origins | Add, change, remove, order of preference, test of the connection |
| Cache | Usage, clearing by address, path or completely, search in cached files, limits and rules by path |
| Load balancer | Algorithm, weights, health check, distribution, events |
| Configuration | Domains, HTTPS, compression, headers, methods, limits per visitor |
| Logs | Requests and messages with search and filters |
| Settings | Account, password, API keys, users, state of the system, audit log |

- **Live:** figures and states change without a reload. If the connection breaks, the page
  says so, asks every 10 seconds instead, and connects again by itself.
- **Safe changes:** purges, removals and settings ask first and say what they do to
  visitors. If two people change the same settings, nobody overwrites the other.
- Light and dark theme, usable on a phone and with the keyboard. Every chart can also be
  read as a table.
- Types come from the API contract: if a page and the API disagree, the build fails.

| Main files | Purpose |
|---|---|
| `frontend/src/pages/` | One file per page |
| `frontend/src/hooks/queries.ts`, `frontend/src/api/client.ts` | Everything that is asked from the API |
| `frontend/src/context/live.tsx`, `backend/src/api/live_hub.cpp` | Live connection |
| `frontend/src/components/DeliveryPath.tsx` | The diagram |

To work on the pages, with the containers running. Changes in `frontend/src` show up at
once at <http://localhost:5173/>:

```powershell
powershell -ExecutionPolicy Bypass -File scripts\frontend-dev.ps1
```

**Known limits:** "forgot password" cannot send e-mail; an administrator creates a link under
Settings, Users. There is no map of visitors: it would need a location database.

## Phases P12 and P13: Monitoring, security, deployment

- `docker-up.ps1` starts 10 containers: the CDN, API server, PostgreSQL, Redis, the
  dashboard behind Nginx, Prometheus and Grafana. It creates all passwords in `.env`.
- Prometheus watches the nodes independently of the dashboard, with 5 alert rules.
  Together with Grafana it needs about 250 MB; set `COMPOSE_PROFILES=` in `.env` to do
  without them.
- Only the router, the dashboard and Grafana can be reached, and only from this computer
  unless `.env` says otherwise.

**Security review**, from outside against the running system:

| Tried | Result |
|---|---|
| Changes from other websites, live connection from another website | Refused (403) |
| 45 logins with wrong passwords in a row | Stopped after 19 (429) |
| Paths leading outside, bodies that are too large, old TLS versions | Refused |
| Management addresses of the nodes without the token | Refused (401, 404) |
| Foreign scripts in the pages | Forbidden by the content security policy |
| Known vulnerabilities in the frontend's packages (`npm audit`) | None |
| Containers | No root, no extra rights; no passwords in the images |

**Before you put it on the internet:**

1. Use a real certificate (`CDN_CERTS`), and set `CDN_DASHBOARD_URL`.
2. Change the password of the first administrator.
3. Best keep the dashboard on a private network (`CDN_DASHBOARD_BIND`).
4. The router also answers `/metrics`, `/cdn/...` and `/cache/purge` for whoever has the
   admin token. The token is long and random; keep `.env` secret.
5. Access logs grow by about 100 bytes per request and server. With much traffic, lower
   `LOG_KEEP_DAYS`.

With Docker Desktop all people seem to have the same address, so 20 failed logins block
everybody for 15 minutes. On a Linux server each address counts for itself.

## Phase P14: System and load tests

| Test | Command | Result |
|---|---|---|
| Whole tasks in a browser, all pages in both themes, on a phone's width, and accessibility (WCAG 2.1 AA, automatic check) | `scripts\e2e-test.ps1` | 10 of 10 passed |
| Pages with a replaced network | `npm test` in `frontend` | 12 of 12 passed |
| Running containers | `scripts\docker-check.ps1` | 35 of 35 passed |
| Answers compared with the contract | `scripts\contract-test.ps1` | 92 answers, no difference |
| API server with PostgreSQL and Redis | `scripts\api-test.ps1` | 32 of 32 passed |
| Engine: memory errors, races between threads | `scripts\docker-test.ps1 -Sanitizer address`, `thread` | 204 of 204 passed in both |
| API server: the same | `scripts\api-test.ps1 -Sanitizer address`, `thread` | 32 of 32 passed in both |
| Engine on Windows | `scripts\build.ps1` | 172 of 172 passed |

**What the platform costs the CDN**, on this computer, 32 visitors at once, cached page:

| | Requests per second | Median | 99% |
|---|---|---|---|
| Without the platform | 11,600 and 12,400 | 2 to 3 ms | 6 ms |
| With platform and monitoring | 10,400 and 11,300 | 2 to 3 ms | 7 to 8 ms |

That is about 10%, because all share one processor; no request failed. At this rate, a
router logs faster than the platform collects. Some log entries are then lost, which the
log says; the counts are exact.

**Two faults that only these runs brought to light**, both fixed:

- While settings were being changed, the router could read response headers that had just
  been freed. Under load that could have crashed it.
- The connection test of an origin used an object after it had been freed.

**Also fixed on the way:** stacked charts painted peaks in the colour of errors that had
not happened; the API server took too long to report an outage of the databases.
