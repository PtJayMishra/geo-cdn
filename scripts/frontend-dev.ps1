# Runs the pages in development mode at http://localhost:5173/: changes in frontend\src
# show up at once. Uses the API of the running system, so start docker-up.ps1 first.
# Needs no Node.js on this computer. Ctrl+C ends it.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
docker run --rm --init --name cdn-frontend-dev --network cdn_control -p 127.0.0.1:5173:5173 `
    -e API_URL=https://web:8090 -e CHOKIDAR_USEPOLLING=true `
    -v "${root}\frontend:/app/frontend" -v "${root}\docs:/app/docs:ro" -v cdn-node-modules:/app/frontend/node_modules `
    -w /app/frontend node:24-alpine sh -c 'npm ci --no-audit --no-fund && npm run types && npx vite --host 0.0.0.0'
