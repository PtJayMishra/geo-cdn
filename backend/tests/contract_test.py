"""Compares the answers of a running API server with docs/platform/openapi.yaml.

Run by scripts/contract-test.ps1. Apart from reading, it saves the routing settings
unchanged, orders a purge of a path that does not exist, and creates and removes an API key.
"""
import json
import os
import sys
import urllib.error
import urllib.request

import yaml
from jsonschema import Draft202012Validator

API, CONTRACT = sys.argv[1:3]
with open(CONTRACT, encoding="utf-8") as file:
    contract = yaml.safe_load(file)


def close_objects(node, inside_all_of=False):
    """Fields that the contract does not mention are errors too: nobody would know them."""
    if isinstance(node, dict):
        if node.get("type") == "object" and "properties" in node and not inside_all_of:
            node.setdefault("unevaluatedProperties", False)
        if "allOf" in node:
            node.setdefault("unevaluatedProperties", False)
        for key, value in node.items():
            close_objects(value, key == "allOf")
    elif isinstance(node, list):
        for value in node:
            close_objects(value, inside_all_of)


# Referred to from other objects, which add fields of their own.
fields = contract["components"]["schemas"].pop("OriginFields")
close_objects(contract)
contract["components"]["schemas"]["OriginFields"] = fields

cookie = ""
problems = 0
checked = set()


def call(method, path, body=None, template=None):
    global cookie, problems
    request = urllib.request.Request(
        API + path, method=method, data=None if body is None else json.dumps(body).encode(),
        headers={"X-CDN-Request": "1", "Cookie": cookie})
    try:
        response = urllib.request.urlopen(request, timeout=20)
    except urllib.error.HTTPError as error:
        response = error
    text = response.read()
    if response.headers.get("Set-Cookie"):
        cookie = response.headers["Set-Cookie"].split(";")[0]
    template = template or path.split("?")[0]
    operation = contract["paths"][template][method.lower()]
    checked.add((method, template))
    found = []
    described = operation["responses"].get(str(response.status))
    if described is None:
        found.append(f"status {response.status} is not in the contract: {text[:300]}")
    else:
        if "$ref" in described:
            described = contract["components"]["responses"][described["$ref"].split("/")[-1]]
        if "content" in described:
            schema = {**described["content"]["application/json"]["schema"],
                      "components": contract["components"]}
            for error in Draft202012Validator(schema).iter_errors(json.loads(text)):
                found.append(f"{error.json_path}: {error.message[:300]}")
        elif text:
            found.append("has a body, but should not")
    print(("FAILED  " if found else "ok      ") + f"{method} {path} {response.status}")
    for problem in found:
        problems += 1
        print("          " + problem)
    return json.loads(text) if text else None


call("GET", "/auth/me")  # Not logged in.
call("POST", "/auth/login", {"email": 5})
call("POST", "/auth/login", {"email": os.environ["CDN_ADMIN_EMAIL"],
                             "password": os.environ["CDN_ADMIN_PASSWORD"]})
call("POST", "/auth/refresh")
edge = call("GET", "/edges")["data"][0]["id"]
origin = call("GET", "/origins")["data"][0]["id"]
for template, operations in contract["paths"].items():
    if "get" not in operations or template == "/live" or ("GET", template) in checked:
        continue
    path = template.replace("{id}", str(edge))
    if template == "/cache/objects":
        path += f"?edge_id={edge}"
    call("GET", path, template=template)
    parameters = operations["get"].get("parameters", [])
    if {"$ref": "#/components/parameters/From"} in parameters:
        call("GET", path + "?from=never", template=template)
        call("GET", path + "?from=2026-01-01T00:00:00Z&to=2026-01-08T00:00:00Z", template=template)
    if {"$ref": "#/components/parameters/Limit"} in parameters:
        call("GET", path + ("&" if "?" in path else "?") + "limit=1", template=template)
call("GET", "/edges/999999", template="/edges/{id}")
call("POST", f"/origins/{origin}/test", template="/origins/{id}/test")
balancer = call("GET", "/loadbalancer/config")["data"]
call("PUT", "/loadbalancer/config", balancer)
call("PUT", "/loadbalancer/config", balancer)  # Now based on an old version.
call("POST", "/cache/purge/path", {"path": "/contract-test-does-not-exist/"})
key = call("POST", "/api-keys", {"name": "contract test", "permissions": ["metrics.read"]})
call("DELETE", f"/api-keys/{key['data']['key']['id']}", template="/api-keys/{id}")
call("POST", "/auth/logout")

print(f"{len(checked)} operations compared, {problems} problem(s)")
sys.exit(1 if problems else 0)
