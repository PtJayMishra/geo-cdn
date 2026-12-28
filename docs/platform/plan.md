# Plan: management platform

Adds a web dashboard, an API server, PostgreSQL and Redis to the CDN engine. The
design is in [architecture.md](architecture.md), the API in
[openapi.yaml](openapi.yaml), the database in `database/migrations`.

A phase is done when its code is complete, its tests pass, the program has been run,
and `PROGRESS.md` is updated. Nothing is ticked before that.

## Where we start

Phases 1 to 10 of the engine cover most of the CDN itself. Missing for a dashboard:

| Needed | Today | Phase |
|---|---|---|
| Change edges, routing and cache rules while running | Read from a file at start | P3 |
| Weighted routing, maintenance and disabled edges | Round robin and least connections only | P3 |
| More than one origin, with fallback | One per edge | P3 |
| Purge by path, search cached objects | An entry is stored under a hash and does not know its URL | P3 |
| Logs that can be searched | Text on the console | P3 |
| CPU and memory use of a node | Not measured | P3 |
| Users, history, API, web pages | Nothing | P4 to P11 |

## Phases

The numbers in brackets are the phases of the original request.

- [x] **P1 Architecture (1).** This plan, the architecture, the database schema with
  tests, and the API contract.
- [x] **P2 Project layout (2).** Engine moves to `backend/`; scripts, Docker files
  and documents follow. All existing tests pass as before. `frontend/` and
  `monitoring/` are created in P6 and P12, together with their first content.
- [x] **P3 Engine for remote control (3 to 6).** Everything in the table above, as
  `/cdn/...` addresses on the nodes. Without an API server, nodes work as today.
- [x] **P4 API server and database (7, 8).** Program `cdn_api`: migrations, login,
  sessions in Redis, roles, API keys, audit log, collection of metrics and logs.
- [x] **P5 API for operation (7).** Edges, origins, cache, routing, configuration,
  analytics, logs. Tests check every answer against `openapi.yaml`.
- [x] **P6 Frontend base (9, 10).** Vite, theme, layout, API client, login, password
  reset, protected routes.
- [x] **P7 Dashboard and analytics (11).**
- [x] **P8 Edges and origins (12).**
- [x] **P9 Cache, routing and configuration (13, 14).**
- [x] **P10 Logs and settings (page 9, 10).** Logs, users, API keys, audit log, profile.
- [x] **P11 Live updates (15).** WebSocket from the API server to the pages.
- [x] **P12 Monitoring and security review (16).** Prometheus, Grafana, and a review of
  every address that can be reached from outside.
- [x] **P13 Deployment (17).** Everything in one Docker Compose file, behind Nginx.
- [x] **P14 System and load tests (18).** Browser tests of whole tasks, failures of each
  part, and the speed of the CDN with the platform attached.

From P6 on the frontend runs against the real API server. There is no mock data at any
point; a page without data says so.

## What the user has to decide or provide

| Question | Until then |
|---|---|
| Mail server for "forgot password" | Without `SMTP_URL`, the page says that an administrator must create a reset link |
| Location database for the map (MaxMind GeoLite2, free account needed) | The map is not shown; locations are never guessed |
| Public domain and certificate | `localhost` with the self-signed certificate |

## Risks

| Risk | Answer |
|---|---|
| 8 GB of memory for Windows, Docker and compilers | Limits per container; Prometheus and Grafana can be left out with a Compose profile |
| The platform slows down the CDN | It is never on the path of a visitor's request; P14 measures it |
| Node.js 21 on this computer is no longer supported by current Vite | The frontend is built and run with Node.js 24 in Docker; installing 24 is optional |
