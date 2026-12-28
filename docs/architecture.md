# CDN architecture

Status: all ten phases are implemented. Phase numbers say when a part was added.

## Components

```
                         Client
                           |  HTTP or HTTPS
                           v
        +------------------------------------------+
        | Router node                    port 8080 |
        |  rate limit -> load balancer -> proxy    |
        |  health checker     purge fan-out        |
        +-------+--------------------------+-------+
                |                          |
                v                          v
        +---------------+          +---------------+
        | Edge 1   8081 |          | Edge 2   8082 |
        | memory cache  |          | memory cache  |
        | disk cache    |          | disk cache    |
        +-------+-------+          +-------+-------+
                |     cache misses only    |
                +------------+-------------+
                             v
                     +---------------+
                     | Origin   9000 |
                     | static files  |
                     +---------------+
```

All roles are one executable, `cdn_node`; the `role` in its configuration file
selects the behaviour. The request router, load balancer and reverse proxy are
separate classes inside the router process, not separate hops: the balancer only
*chooses* an edge, so a network hop for it would add latency and nothing else.

Nodes communicate only over HTTP/1.1. There is no shared state between edges, so
an edge can fail or join without coordination.

| From | To | Purpose | Phase |
|---|---|---|---|
| Client | Router | Content requests | 5-6 |
| Router | Edge | Proxied requests over reused connections | 6 |
| Router | Edge | `GET /health` on a timer | 5 |
| Router | Edge | Authenticated `GET /cdn/status` when asked for its own | 7 |
| Router | Edge | Authenticated purge fan-out | 8 |
| Edge | Origin | Cache fills and revalidation | 3-4 |

## Request flow

1. The router validates the request, applies the rate limit, and picks a healthy
   edge by round-robin or least-connections.
2. The proxy forwards it. If the edge cannot be reached, it retries another
   healthy edge, for GET and HEAD only because other methods may not be safe to
   repeat.
3. The edge computes the cache key and looks in memory, then on disk.
   - **Fresh hit:** reply at once.
   - **Stale entry:** revalidate with `If-None-Match` / `If-Modified-Since`; a
     304 renews the entry without transferring the body.
   - **Miss:** fetch from the origin, store if `Cache-Control` allows it, reply.
4. Simultaneous misses for one key share a single origin fetch (request
   coalescing), which is also what prevents a cache stampede.

## Design decisions

**Coroutines on a small thread pool.** Each connection is a C++20 coroutine on
its own Asio strand. Code reads sequentially, no thread blocks on I/O, and
per-connection state needs no locks.

**Cache.** The key is a SHA-256 of the host (in lower case), path and query,
so request text never becomes a file name. Memory and disk tiers are each bounded
in bytes and evict by LRU (hash map plus linked list, O(1)). Disk files are written
to a temporary name and renamed, so a crash cannot leave a half-written entry. `no-store` and `private` responses are never cached.

**Health checks.** An edge leaves rotation after several consecutive
failures and returns after several consecutive successes, so that one lost probe
does not cause flapping.

**Administration.** `/metrics`, `/cdn/status` and `/cache/purge` need a
bearer token, compared in constant time and read from an environment variable so
that it is never in a committed file. `/health` stays public but reveals only
identity and uptime.

## Phase 1 classes

| Class | Responsibility |
|---|---|
| `common::NodeConfig` | Typed, validated configuration; unknown keys are errors |
| `network::IoThreadPool` | Threads running one `io_context` |
| `network::HttpServer` | Accepting, parsing, limits, timeouts, keep-alive, draining |
| `network::Reply` | Type-erased response, so a later phase can stream files |
| `network::EndpointDispatcher` | Exact path and method to handler; fallback for content |
| `monitoring::makeHealthHandler` | `GET /health` |

`HttpServer` knows nothing about CDN roles: it calls one `Handler` coroutine.
Phases 2-6 supply handlers and leave the connection code alone.

## Phase 2 classes

| Class or function | Responsibility |
|---|---|
| `origin::makeStaticFileHandler` | Files, directories, conditional requests, streaming |
| `origin::toRelativePath` | Lexical check and single decoding of a URL path |
| `origin::mimeTypeFor` | Extension to content type |

A path is checked twice: lexically before touching the disk, then by resolving
links and Windows short names and confirming the real file is inside the root and
not hidden.

## Phase 3 classes

| Class or function | Responsibility |
|---|---|
| `edge::makeEdgeHandler` | Origin request, client response, 502 and 504 |
| `network::UpstreamClient` | Connection pool, timeouts, retry; the proxy (Phase 6) can reuse it |
| `network::BodySource` | A body that arrives over time; `HttpServer` relays it piece by piece |
| `network::copyEndToEndFields` | Drops hop-by-hop headers |

Each origin connection has its own strand, because it outlives the client session
that opened it. Only GET and HEAD use pooled connections: the origin may close one
just as it is reused, and other methods may not be safe to repeat.

## Phase 4 classes

| Class or function | Responsibility |
|---|---|
| `cache::evaluatePolicy` | RFC 9111 rules for a shared cache: storable, lifetime, age |
| `cache::CacheStore` | Memory tier in front of the disk tier |
| `cache::DiskCache` | One checksummed file per entry; index rebuilt at start |
| `cache::LruCache` | Byte-bounded LRU used by both tiers |
| `cache::SingleFlight` | Request coalescing |
| `network::isNotModified` | Conditional requests, shared by origin and edge |

All disk work of an edge runs on one thread, in order. That keeps blocking I/O off
the network threads and rules out races between writing, reading and deleting the
same file.

A cacheable response is received completely before it is stored and sent. A slow
client therefore cannot hold up others waiting for the same file, and a truncated
body becomes a 502 instead of a broken cache entry. Larger responses are streamed.

## Phase 5 classes

| Class or function | Responsibility |
|---|---|
| `router::Edge` | Address, health state with thresholds, requests in progress |
| `router::startHealthChecks` | One probing coroutine per edge |
| `router::LoadBalancer` | Round-robin or least-connections over healthy edges |
| `router::EdgeLease` | Counts a request as active on its edge while it lives |

An edge is not used before its first successful probe, so a router that starts
first never sends anyone to an edge that is not running yet.

## Phase 6 classes

| Class or function | Responsibility |
|---|---|
| `proxy::makeProxyHandler` | Choosing, forwarding, failover, 502, 503 and 504 |
| `network::makeForwardedRequest` | Request for the next node; used by router and edge |
| `network::makeRelayedReply` | Response for the client; used by router and edge |
| `network::ConnectError` | Marks a request that was never sent and is safe to repeat |

A timeout is not retried on another edge: the client would wait as long again, and
the usual cause, a slow origin, is shared by all edges.

## Phase 7 classes

| Class or function | Responsibility |
|---|---|
| `monitoring::ServerStats` | Lock-free counters and latency histogram |
| `edge::EdgeStats` | Cache results and origin requests of an edge |
| `monitoring::MonitoredNode` | Collects everything a node can report |
| `monitoring::makeMetricsHandler` | `/metrics` |
| `monitoring::makeStatusHandler` | `/cdn/status`, on a router including its edges |
| `monitoring::requireToken` | Bearer token check around an admin handler |

`HttpServer` reports each finished response to an observer and still knows nothing
about monitoring.

## Phase 8 classes

| Class or function | Responsibility |
|---|---|
| `network::makeTlsContext` | Certificate, key and TLS versions |
| `cache::addCompressedBodies`, `cache::chooseEncoding` | gzip and Brotli forms of an entry |
| `network::evaluateRange` | Range and If-Range, shared by origin and edge |
| `router::RateLimiter` | Token bucket per IPv4 address or IPv6 /64, at most 100,000 of them |
| `monitoring::makePurgeHandler`, `makePurgeFanOutHandler` | Purging on an edge and from the router |
| `monitoring::EdgeClients` | Admin requests from the router to its edges |

Edges ask the origin for uncompressed bodies and compress them themselves, on a
thread of their own. One origin request then serves every encoding and every range.

A purge must also stop responses that are already on their way from the origin. Each
purge raises a generation number, and a response is only stored if the number has
not changed since it was requested.

## Phase 9: behaviour under overload

Visitors can fill the following, so each has a limit. Reaching it lowers the
quality of the service instead of stopping it.

| Resource | Limit | Beyond it |
|---|---|---|
| Memory for response bodies, wherever they are (`cache::MemoryBudget`) | `memory_bytes` + 64 MiB waiting for the disk + 64 MiB on their way | Responses are streamed without being stored |
| Bodies waiting to be written to disk | 64 MiB | Stored in memory only |
| Bodies waiting to be compressed | 2 MiB | Stored uncompressed |
| Saving files during shutdown | 2 seconds | Not saved |
| Connections per client (`max_connections_per_client`) | 250 at the router | Closed |
| Requests per client (`rate_limit`) | 200 a second at the router | 429 |

The system tests, the load test and `backend/tests/cluster.cpp` run `cdn_node` as separate
processes. On Windows they belong to a job object, so none survives if a test
program is stopped.

## Phase 10: containers

One image, `cdn-node`, serves every role, as the program does. `compose.yaml` starts
it four times with the configuration files in `docker/config`.

```
  visitors --> 8080, 8443 --> router --+--> edge1 --+--> origin --> ./content
              network "public"         +--> edge2 --+    (read-only)
                                       network "internal"
```

| Decision | Reason |
|---|---|
| Only the router has published ports; the network `internal` has no way out | Nobody can go around the rate limit, and edges and origin need nothing from outside |
| Ports are bound to 127.0.0.1 unless `CDN_BIND` says otherwise | Nothing is exposed by accident |
| No root, no capabilities, read-only file system, limits for memory and processes | A break-in or a fault stays inside its container |
| One volume per edge for the cache | It survives a new container; edges still share nothing |
| Nodes find each other by service name, looked up for every new connection | A recreated container may have another address |
| Logs only go to the console | Docker collects and rotates them |
| `/health` as health check | The router starts once the edges are ready; `docker compose up --wait` returns when all are |
| The compiler stays in its own build stage | The image contains only the program and its libraries |

### Limits enforced for every request

| Condition | Result |
|---|---|
| Malformed syntax, bad or conflicting framing headers | 400, close |
| HTTP/1.1 without exactly one `Host` | 400, close |
| Headers over `max_header_bytes` | 431, close |
| Body over `max_body_bytes` | 413, close |
| Request not complete within `request_timeout_ms` | close |
| Client reads nothing for `write_timeout_ms` | close |
| No request within `idle_timeout_ms` | close |
| `max_connections`, or `max_connections_per_client` from one address, already open | close |
| Handler throws | 500 without internal detail, connection kept |

### Shutdown

The first Ctrl+C (or SIGTERM) stops accepting, closes idle connections, and
waits up to `drain_timeout_ms` for requests in progress. A second one exits
immediately.
