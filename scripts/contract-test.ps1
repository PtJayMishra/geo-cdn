# Compares the answers of the running API server with the API contract. Start
# everything with docker-up.ps1 first.
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
# The settings are read by Docker itself, so no password appears on the command line.
docker run --rm --network cdn_control --env-file "$root\.env" -v "${root}:/source:ro" python:3.13-alpine `
    sh -c 'pip install -q --root-user-action=ignore --disable-pip-version-check pyyaml jsonschema && python /source/backend/tests/contract_test.py http://api:8070/api /source/docs/platform/openapi.yaml'
if ($LASTEXITCODE) { throw 'The answers do not match the contract' }
