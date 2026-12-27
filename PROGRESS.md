# Project progress

What has been built in each phase, and how to run the project as it stands.
Updated at the end of every phase.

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
| 10 | Docker deployment | Next |

**What works today:** the origin serves a real website from the `content` folder,
and both edges deliver the same website. They fetch each file from the origin once
and then answer from their cache in memory and on disk. The router
watches the edges and passes every request through a healthy one, so visitors need
only its address.

## How to run it

All commands are for PowerShell, from the project folder.

**1. Install the tools (once).** Skip this if `C:\msys64\ucrt64\bin\g++.exe`
exists. Otherwise follow "Install the toolchain" in [README.md](README.md).

**2. Build and test.**

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

Expected near the end: `100% tests passed out of 142`.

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
| `src/main.cpp` | Starts a node from its configuration |
| `src/common/config.cpp` | Reads and validates configuration |
| `src/network/http_server.cpp` | Connections, limits, timeouts, shutdown |
| `src/network/endpoint_dispatcher.cpp` | Chooses the handler for a request |
| `src/monitoring/health.cpp` | `/health` |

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
| `src/origin/static_file_handler.cpp` | Finds, checks and sends files |
| `src/origin/url_path.cpp` | Turns a URL into a safe relative path |
| `src/origin/mime_types.cpp` | Extension to content type |
| `src/common/http_date.cpp` | HTTP date format |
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
| `src/edge/edge_handler.cpp` | Turns a client request into an origin request and back |
| `src/network/upstream_client.cpp` | HTTP client with connection reuse and timeouts |
| `src/network/forwarding.cpp` | Which headers may be passed on |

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
| `src/cache/cache_policy.cpp` | What may be stored, and for how long |
| `src/cache/cache_store.cpp` | Memory tier in front of the disk tier |
| `src/cache/disk_cache.cpp` | Files, checksums, clean-up at start |
| `include/cache/single_flight.hpp` | One origin request for many clients |
| `src/edge/edge_handler.cpp` | Puts the pieces together |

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
| `src/router/health_checker.cpp` | Probes the edges |
| `src/router/edge.cpp` | Decides when an edge counts as healthy |
| `src/router/load_balancer.cpp` | Chooses an edge |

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
| `src/proxy/proxy_handler.cpp` | Chooses, forwards, and tries again |
| `src/network/forwarding.cpp` | Forwarding rules, now shared by router and edges |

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
| `src/monitoring/server_stats.cpp` | Counters and response times |
| `src/monitoring/admin.cpp` | `/metrics`, `/cdn/status` and the token check |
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
| `src/network/tls.cpp`, `src/network/http_server.cpp` | HTTPS |
| `src/cache/compression.cpp` | gzip and Brotli, and which one a client gets |
| `src/network/range.cpp` | Which part of a file was asked for |
| `src/router/rate_limiter.cpp` | Requests per address |
| `src/monitoring/purge.cpp` | Clearing the caches |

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
| `tests/system_test.cpp` | System tests |
| `tests/cluster.cpp` | Runs all nodes as separate processes |
| `tests/fuzz_test.cpp` | Fuzz tests |
| `tests/load_test.cpp` | Load test |
| `include/cache/memory_budget.hpp` | The limit for response bodies |

**Known limits:** the load test shares the processor with the nodes, so real
servers would be faster. The tools that search for races between threads and for
wrong memory access are not part of this Windows toolchain; they can be used under
Linux in Phase 10.
