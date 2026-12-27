# CDN in C++20

A small content delivery network: a router, caching edge servers and an origin,
built on Boost.Asio and Boost.Beast. See [docs/architecture.md](docs/architecture.md).

## Status

Phases 1 (HTTP server), 2 (origin), 3 (edge), 4 (cache), 5 (router), 6 (proxy),
7 (monitoring), 8 (HTTPS, compression, ranges, rate limiting, purging) and
9 (testing) are done. The origin serves files, the edges cache them in memory and
on disk, and the router passes each request through a healthy edge.
[PROGRESS.md](PROGRESS.md) explains each finished phase and how to try it.

## Install the toolchain (Windows)

```powershell
winget install -e --id MSYS2.MSYS2
C:\msys64\usr\bin\bash.exe -lc 'pacman -Syu --noconfirm'
C:\msys64\usr\bin\bash.exe -lc 'P=mingw-w64-ucrt-x86_64; pacman -Syu --needed --noconfirm $P-gcc $P-cmake $P-ninja $P-boost $P-nlohmann-json $P-spdlog $P-gtest $P-openssl $P-zlib $P-brotli'
```

This does not change your `PATH`; the scripts below add the toolchain only while
they run.

## Build and test

```powershell
powershell -ExecutionPolicy Bypass -File scripts\build.ps1
```

Add `-Config Debug` for a debug build or `-SkipTests` to only compile. The tests
include the whole system running as separate processes, and randomly damaged input
for every parser.

`scripts\load-test.ps1` measures the speed; it takes about a minute.

## Run

```powershell
powershell -ExecutionPolicy Bypass -File scripts\run.ps1
```

This starts all four nodes; Ctrl+C stops them gracefully. For a single node, use
`scripts\run.ps1 -Nodes edge1`.

| Node | Port | Configuration |
|---|---|---|
| Router | 8080, HTTPS 8443 | `config/router.json` |
| Edge 1 | 8081 | `config/edge1.json` |
| Edge 2 | 8082 | `config/edge2.json` |
| Origin | 9000 | `config/origin.json` |

```powershell
curl.exe -i http://127.0.0.1:8081/health
```

```
HTTP/1.1 200 OK
Server: cdn
Content-Type: application/json
Content-Length: 65

{"name":"edge-1","role":"edge","status":"ok","uptime_seconds":12}
```

Nodes listen on `127.0.0.1` only. Set `server.address` to `0.0.0.0` to expose one.
Logs go to the console and to `logs/<name>.log`.
