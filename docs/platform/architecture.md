# Architecture of the management platform

The CDN engine is described in [../architecture.md](../architecture.md). This document
covers what is added around it.

## Overview

```
     visitors                                  administrators
        |                                            |
        | 8080, 8443                                 | 8090 (HTTPS)
        v                                            v
  +-----------+                               +-------------+
  |  router   |                               |    nginx    |
  +--+-----+--+                               +--+-------+--+
     |     |                          pages      |       |  /api, /api/live
     v     v                                     v       v
 +------+ +------+                     +----------+  +----------+
 |edge 1| |edge 2|                     | frontend |  | cdn_api  |
 +--+---+ +---+--+                     | (static) |  |  (C++)   |
    |         |                        +----------+  +-+--+--+--+
    v         v                                        |  |  |
  +-------------+                       +--------------+  |  +-------------+
  |  origin(s)  |                       v                 v                v
  +-------------+                 +------------+      +-------+    every node:
                                  | PostgreSQL |      | Redis |    /cdn/* with the
                                  +------------+      +-------+    admin token
```

There are two separate paths. **Data path:** visitor, router, edge, origin. **Control
path:** browser, Nginx, API server, nodes. They share no port and no process.

If the API server, a database or Nginx fails, visitors notice nothing: nodes keep
their last configuration. Only the dashboard stops.

### Differences from the diagram in the request

| Request | Here | Reason |
|---|---|---|
| Nginx in front of everything | In front of the dashboard only | The router already does HTTPS and limits per visitor. Behind Nginx it would see one address for all visitors, and each request would take one more hop |
| Load balancer and cache engine as boxes of their own | Classes inside the router and the edges | A network hop between them would only cost time |
| One backend program | `cdn_node` and `cdn_api`, sharing one library | Database libraries and user accounts have no place in a program that faces the public |

## Parts

| Part | Technology | Task |
|---|---|---|
| `cdn_node` | C++20, Beast | Router, edges, origin, as today, plus remote control |
| `cdn_api` | C++20, Beast, libpqxx, hiredis | REST, WebSocket, collector, reconciler |
| `frontend` | React, TypeScript, Vite, Tailwind, shadcn/ui, TanStack Query | Pages; compiled to static files |
| Nginx | | HTTPS, static files, passes `/api` on, security headers |
| PostgreSQL 18 | | Everything permanent |
| Redis | | Sessions, login limits, latest state of the nodes |
| Prometheus, Grafana | | Independent monitoring from `/metrics`; the dashboard does not depend on them |

`cdn_api` uses the engine's `HttpServer`, so limits, timeouts and orderly shutdown are
those that are already tested. PostgreSQL and Redis calls block; they run on a thread
pool of their own and never on a network thread.

Inside `cdn_api`:

| Module | Task |
|---|---|
| `api/` | Routes, validation, JSON envelope, one file per group of addresses |
| `security/` | Argon2id, sessions, permissions, API keys, login limits |
| `database/` | Connection pool, migrations, one repository class per group of tables |
| `control/Collector` | Fetches status and logs of every node, computes differences, stores them |
| `control/Reconciler` | Brings every node to the desired configuration and delivers purges |
| `api/LiveHub` | WebSocket connections |

## Data flow

### A change of the configuration

1. The browser sends `PUT /api/loadbalancer/config`.
2. The API server checks session, permission and values, then stores a new version in
   `cdn_configurations` and a record in `audit_logs`, in one transaction.
3. The reconciler sends each node its part: `PUT /cdn/config` with the version.
4. The node checks everything first and then changes over at once. A request in progress
   finishes with the old settings. The node saves the document and uses it after a restart.
5. Every 5 seconds the reconciler compares the version each node reports with the desired
   one and sends it again if they differ. So a node that was down catches up by itself.

The dashboard shows a change as "applying" until every node has confirmed it.
Adding an edge registers a `cdn_node` that is already running; the platform does not
start containers.

### Metrics

1. Every 5 seconds the collector asks each node for `/cdn/status`.
2. Nodes report counters since their start. The collector stores differences. If
   its start number changed, the node restarted and counts from zero.
3. Rows cover 10 seconds; older ones are added up to minutes and hours.
4. Latency is stored as a histogram, because percentiles cannot be averaged.
5. The latest state goes to Redis and through the WebSocket to the pages.

| Data | Kept |
|---|---|
| 10-second rows | 1 day |
| Minute rows | 14 days |
| Hour rows | 1 year |
| Access and error logs | 7 days (`LOG_KEEP_DAYS`) |

Totals come from the router. Adding the edges would count every request twice.

### Logs

Each node keeps its last 10,000 log entries in memory and gives them out at
`GET /cdn/logs?after=<number>`. The collector fetches what is new and stores it in
batches. If a node logs more than can be fetched, entries are lost; the numbers show how
many, and the page says so. Logging never slows down a visitor's request.

Access logs contain visitors' addresses, so they need the permission `logs.read` and are
deleted after 7 days.

### Purging

A purge is stored first and then delivered to every edge. An edge that is down gets it
within seconds of its return. This closes a gap of the engine, where such an edge kept
its old files.

## Node interface (new in P3)

All need the admin token. The router answers for itself and never passes `/cdn/*` on to an
edge, so visitors cannot reach the edges' addresses even with the token.

| Address | Purpose |
|---|---|
| `GET /cdn/status` | As today, plus status classes, histogram, CPU, memory, configuration version |
| `PUT /cdn/config` | New configuration, `{"version": 7, "router": {...}}` or `"edge"`; saved for the next start |
| `GET /cdn/logs?after=` | Log entries as JSON |
| `GET /cdn/cache/objects?prefix=&after=&limit=` | Cached objects: URL, size, age, expiry |
| `POST /cache/purge` | As today, plus `{"path": "/images/"}` |

## State of an edge

| State | Condition |
|---|---|
| Maintenance | Chosen by an administrator; finishes requests, gets no new ones |
| Disabled | Chosen by an administrator |
| Offline | The router's health check fails |
| Degraded | Online, but in the last minute over 5% of its answers were 5xx, or its origin failed, or it does not have the current configuration |
| Online | Otherwise |

## API conventions

- Success: `{"data": ...}`, lists also `"next_cursor"`. Error:
  `{"error": {"code": "validation_failed", "message": "...", "fields": {"port": "..."}}}`.
- 400 malformed, 401 not logged in, 403 not allowed, 404, 409 conflict, 422 invalid
  values, 429 too many attempts, 503 database or node not reachable.
- Lists use cursors instead of page numbers: new log entries would otherwise shift pages.
- Configuration changes send the version they are based on. If someone else was faster,
  the answer is 409 instead of silently overwriting their change.
- Times are UTC in ISO 8601.

## Security

| Topic | Decision |
|---|---|
| Passwords | Argon2id (19 MiB, 2 passes), at least 12 characters. A login takes the same time for unknown users |
| Sessions | Random 256-bit token in an `HttpOnly`, `Secure`, `SameSite=Strict` cookie; only its hash is in Redis. 30 minutes unused or 12 hours end it. JavaScript never sees it, so injected code cannot steal it |
| `POST /api/auth/refresh` | Replaces the session token with a new one |
| Forged requests from other sites | `SameSite`, and every change needs the header `X-CDN-Request`, which other sites cannot send |
| API keys | `Authorization: Bearer cdn_...`; shown once, stored as a hash, limited to chosen permissions |
| Permissions | Checked by the API server for each address. The frontend only hides what would be refused |
| Login attempts | 5 per account and 20 per address in 15 minutes |
| First administrator | From `CDN_ADMIN_EMAIL` and `CDN_ADMIN_PASSWORD`, only if there are no users |
| Registration | Off unless `REGISTRATION_ENABLED=true`; new users are viewers |
| Requests made by the server (origin test, new edge) | Only to an address of a registered node, never an address from the request; answers are not passed on. Link-local addresses are refused |
| SQL | Parameters only |
| Audit log | The database itself refuses changes and deletions |
| Networks | PostgreSQL, Redis and nodes are not published. Redis needs a password |
| Secrets | Environment only; never in answers, logs or the audit log |

## Redis

| Key | Content | Lifetime |
|---|---|---|
| `session:<hash>` | User, epoch, start | 30 min, renewed by use |
| `login:<account or address>` | Failed attempts | 15 min |
| `node:<name>` | Latest status | 30 s |
| `live` (channel) | Events for WebSockets | - |

If Redis is lost, everyone has to log in again; nothing else is lost.

## Frontend

```
main.tsx - providers (theme, query, auth) - router
  layouts/   AuthLayout, AppLayout (sidebar, top bar)
  pages/     one folder per page, loaded when first opened
  components/ui       shadcn/ui
  components/         charts, tables, status, confirmation
  api/       client.ts (Axios), one file per group, types generated from openapi.yaml
  hooks/     queries and changes per topic, useLive
```

- Types are generated from `openapi.yaml`. If the API and a page disagree, the build fails.
- The server's data lives only in TanStack Query. Live events update the same entries, so
  a page has one source of truth.
- WebSocket: reconnects after 1, 2, 4 ... 30 seconds and then loads everything again.
  Until then pages poll, and the top bar shows that live updates are interrupted.
- Each page handles four cases: loading, error with retry, no data yet, and data.
- Every purge, removal and routing change asks for confirmation and names its effect.

## Folders (from P2)

```
backend/     CMakeLists.txt, include/, src/, tests/
             modules: api cache common control database edge monitoring network
             origin proxy router security
frontend/    src/, package.json, vite.config.ts
database/    migrations/, schema.sql (generated), test.sql
monitoring/  Prometheus and Grafana configuration
config/  content/  docker/  docs/  scripts/  compose.yaml  .env.example
```
