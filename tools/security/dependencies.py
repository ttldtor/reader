#!/usr/bin/env python3
# Copyright (c) 2027 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Create a source dependency SBOM and query published OSV advisories.

Run python tools/security/dependencies.py check
    python tools/security/dependencies.py sbom --output NEW_FILE
    python tools/security/dependencies.py audit --output NEW_FILE

Defaults: repository inferred from this file, tools/security/inventory.json,
OSV HTTPS API, four concurrent queries, 20-second request timeout.
check and sbom are offline. audit sends only public repository/version/commit
identities to https://api.osv.dev/v1/query, never source text or local paths.
All commands check recorded metadata hashes and declared dependency coverage.
Outputs must not already exist. SBOM is CycloneDX 1.6 pre-build inventory,
including optional, adapted and development components, not a binary link map.
Unknown transitive identities remain explicit coverage gaps.
Exit 0: pass/help or no advisory matches, 1: advisory matches, 2: invalid
arguments, metadata drift, incomplete API response, network or filesystem error.
No build, extraction, dependency update or product process is started.

RU: check проверяет реестр без сети; sbom создаёт CycloneDX 1.6;
audit запрашивает опубликованные advisory OSV по публичным идентификаторам.
--root задаёт корень проекта, --inventory задаёт JSON-реестр относительно корня.
--output обязателен для sbom/audit и должен указывать новый файл.
Коды 0 — успех/справка, 1 — совпадения advisory, 2 — ошибка.
Неизвестные версии и транзитивный состав явно остаются пробелами покрытия.
"""
from __future__ import annotations

import argparse
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime, timezone
import hashlib
import json
from pathlib import Path
import re
import sys
import time
import urllib.error
import urllib.request

OSV_URL = "https://api.osv.dev/v1/query"
MAX_RESPONSE_BYTES = 32 * 1024 * 1024
MAX_PAGES = 20
MAX_COMPONENTS = 512
BUNDLED_SOURCES = "tools/security/bundled-sources.json"
COMMIT = re.compile(r"[0-9a-f]{40}\Z")
DECLARATION = re.compile(r"(?im)^\s*FetchContent_Declare\s*\(\s*([A-Za-z0-9_]+)")


def repository_path(root, relative):
    """Resolve tracked metadata without allowing paths outside the source root."""
    path = (root / relative).resolve()
    if not path.is_relative_to(root.resolve()):
        raise ValueError(f"Inventory path escapes repository: {relative}")
    return path


def check_bundled_sources(root, components):
    """Bind OSV queries to the reviewed snapshots and the parent that shipped them."""
    items = {item["id"]: item for item in components}
    bundled = {key for key, item in items.items() if BUNDLED_SOURCES in item["evidence"]}
    if not bundled:
        return
    sources = json.loads(repository_path(root, BUNDLED_SOURCES).read_text(encoding="utf-8-sig"))
    if bundled != set(sources):
        raise ValueError("Bundled source membership changed")
    for key, source in sources.items():
        item = items[key]
        parent = items[source["parent"]]
        if (item.get("parent") != parent["id"] or parent["version"] != source["parent_version"]
                or parent.get("query") != source["parent_query"]):
            raise ValueError(f"Bundled source parent changed: {key}")
        query = {"commit": source["commit"]} if "commit" in source else None
        if item.get("query") != query or item.get("version") != source["version"]:
            raise ValueError(f"Bundled source identity changed: {key}")
        if query and item["source"] != source["upstream"]:
            raise ValueError(f"Bundled source repository changed: {key}")


def load_inventory(root, inventory_path):
    inventory = json.loads(inventory_path.read_text(encoding="utf-8"))
    components = inventory["components"]
    if not components or len(components) > MAX_COMPONENTS:
        raise ValueError("Invalid component count")
    ids = {item["id"] for item in components}
    if len(ids) != len(components):
        raise ValueError("Duplicate component identity")
    for item in components:
        if not item.get("name") or not item.get("evidence"):
            raise ValueError(f"Missing component evidence: {item['id']}")
        if item.get("parent") and item["parent"] not in ids:
            raise ValueError(f"Unknown parent: {item['id']}")
        query = item.get("query")
        if query is None:
            if not item.get("unqueried_reason"):
                raise ValueError(f"Missing advisory coverage reason: {item['id']}")
        elif set(query) == {"commit"}:
            if not COMMIT.fullmatch(query["commit"]):
                raise ValueError(f"Invalid public commit: {item['id']}")
        elif set(query) == {"package", "version"}:
            package = query["package"]
            if (set(package) != {"name", "ecosystem"} or package["ecosystem"] != "GIT"
                    or not package["name"].startswith("https://") or not query["version"]):
                raise ValueError(f"Invalid public Git tag: {item['id']}")
        else:
            raise ValueError(f"Unsupported advisory identity: {item['id']}")
        for evidence in item["evidence"]:
            expected = inventory["metadata"][evidence]
            text = repository_path(root, evidence).read_text(encoding="utf-8-sig")
            actual = hashlib.sha256(text.replace("\r\n", "\n").encode("utf-8")).hexdigest()
            if actual != expected:
                raise ValueError(f"Dependency metadata changed, review inventory: {evidence}")
    check_bundled_sources(root, components)
    actual_fetch = set()
    for relative in inventory["cmake_roots"]:
        path = repository_path(root, relative)
        candidates = [path] if path.is_file() else path.rglob("*")
        for candidate in candidates:
            if candidate.is_file() and (candidate.name == "CMakeLists.txt" or candidate.suffix == ".cmake"):
                for name in DECLARATION.findall(candidate.read_text(encoding="utf-8-sig")):
                    actual_fetch.add(candidate.relative_to(root).as_posix() + ":" + name)
    expected_fetch = set(inventory["fetchcontent"])
    if actual_fetch != expected_fetch:
        raise ValueError(f"FetchContent inventory drift: added={sorted(actual_fetch - expected_fetch)}, "
                         f"removed={sorted(expected_fetch - actual_fetch)}")
    referenced = {ref for refs in inventory["fetchcontent"].values() for ref in refs}
    for directory, expected_names in inventory["vendor_roots"].items():
        actual_names = {p.name for p in repository_path(root, directory).iterdir() if p.is_dir()}
        if actual_names != set(expected_names):
            raise ValueError(f"Vendor directory inventory drift: {directory}")
        referenced.update(ref for refs in expected_names.values() for ref in refs)
    if not referenced.issubset(ids):
        raise ValueError("Coverage refers to unknown component")
    return inventory


def make_sbom(inventory):
    components = []
    for item in inventory["components"]:
        component = {"type": item.get("type", "library"), "bom-ref": item["id"], "name": item["name"],
                     "scope": item.get("scope", "required"),
                     "properties": [{"name": "dependency:role", "value": item["role"]},
                                    {"name": "dependency:evidence", "value": ",".join(item["evidence"])}]}
        if item.get("version"):
            component["version"] = item["version"]
        if item.get("source"):
            component["externalReferences"] = [{"type": "vcs", "url": item["source"]}]
        if "commit" in (item.get("query") or {}):
            component["properties"].append({"name": "dependency:osv-commit",
                                             "value": item["query"]["commit"]})
        if item.get("sha256"):
            component["hashes"] = [{"alg": "SHA-256", "content": item["sha256"]}]
        if item.get("unqueried_reason"):
            component["properties"].append({"name": "dependency:advisory-gap",
                                             "value": item["unqueried_reason"]})
        components.append(component)
    root_ref = "application"
    children = {}
    for item in inventory["components"]:
        children.setdefault(item.get("parent", root_ref), []).append(item["id"])
    return {"bomFormat": "CycloneDX", "specVersion": "1.6", "version": 1,
            "metadata": {"component": {"type": "application", "bom-ref": root_ref,
                                       "name": inventory["project"]},
                         "lifecycles": [{"phase": "pre-build"}]},
            "components": components,
            "dependencies": [{"ref": parent, "dependsOn": sorted(refs)} for parent, refs in sorted(children.items())],
            "compositions": [{"aggregate": "incomplete", "assemblies": [root_ref]}]}


def post_query(payload):
    request = urllib.request.Request(OSV_URL, json.dumps(payload).encode("utf-8"),
                                     {"Content-Type": "application/json", "User-Agent": "dependency-inventory/1"})
    for attempt in range(3):
        try:
            with urllib.request.urlopen(request, timeout=20) as response:
                raw = response.read(MAX_RESPONSE_BYTES + 1)
            if len(raw) > MAX_RESPONSE_BYTES:
                raise ValueError("OSV response exceeded the size limit")
            document = json.loads(raw)
            if not isinstance(document, dict):
                raise ValueError("OSV response is not an object")
            if document.get("error"):
                raise ValueError("OSV returned an API error")
            return document
        except urllib.error.HTTPError as error:
            if error.code not in (429, 500, 502, 503, 504) or attempt == 2:
                raise
        except (urllib.error.URLError, TimeoutError):
            if attempt == 2:
                raise
        time.sleep(2 ** attempt)
    raise RuntimeError("OSV retry limit exceeded")


def query_component(item, fetch=post_query):
    result = {"component": item["id"], "query": item.get("query"), "advisories": []}
    if result["query"] is None:
        result.update(status="unqueried", reason=item["unqueried_reason"])
        return result
    payload = dict(result["query"])
    tokens = set()
    try:
        for _ in range(MAX_PAGES):
            response = fetch(payload)
            advisories = response.get("vulns", [])
            if not isinstance(advisories, list):
                raise ValueError("Malformed OSV advisory list")
            for advisory in advisories:
                if not isinstance(advisory, dict) or not isinstance(advisory.get("id"), str):
                    raise ValueError("Malformed OSV advisory identity")
                if not advisory.get("withdrawn"):
                    result["advisories"].append({key: advisory[key] for key in
                                                 ("id", "aliases", "modified", "summary", "references")
                                                 if key in advisory})
            token = response.get("next_page_token")
            if not token:
                result["status"] = "matched" if result["advisories"] else "no-match"
                return result
            if not isinstance(token, str) or token in tokens:
                raise ValueError("Repeated or invalid OSV pagination token")
            tokens.add(token)
            payload["page_token"] = token
        raise ValueError("OSV pagination exceeded the limit")
    except (OSError, ValueError, TimeoutError) as error:
        result.update(status="error", error=str(error))
        return result


def audit(inventory, fetch=post_query):
    with ThreadPoolExecutor(max_workers=4) as executor:
        results = list(executor.map(lambda item: query_component(item, fetch), inventory["components"]))
    return {"project": inventory["project"], "database": OSV_URL,
            "checked_utc": datetime.now(timezone.utc).isoformat(),
            "coverage": "partial", "limitations": inventory["limitations"], "results": results}


def write_new(path, document):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(document, stream, indent=2, ensure_ascii=False)
        stream.write("\n")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[2],
                        help="Source root, default inferred from this file.")
    parser.add_argument("--inventory", default="tools/security/inventory.json",
                        help="Inventory relative to source root.")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("check", help="Validate metadata and source coverage offline.")
    for name in ("sbom", "audit"):
        command = commands.add_parser(name, help="Write CycloneDX SBOM." if name == "sbom" else "Query OSV.")
        command.add_argument("--output", type=Path, required=True, help="New output JSON file.")
    args = parser.parse_args(argv)
    try:
        root = args.root.resolve()
        inventory = load_inventory(root, repository_path(root, args.inventory))
        if args.command == "check":
            print(f"Validated {len(inventory['components'])} dependency identities")
            return 0
        # Reject an existing result before making network requests.
        if args.output.exists() or not args.output.parent.is_dir():
            raise ValueError("Output must be a new file in an existing directory")
        document = make_sbom(inventory) if args.command == "sbom" else audit(inventory)
        write_new(args.output, document)
        if args.command == "audit":
            states = [result["status"] for result in document["results"]]
            print(f"Advisory queries: {states.count('no-match')} no-match, {states.count('matched')} matched, "
                  f"{states.count('unqueried')} unqueried, {states.count('error')} errors; coverage partial")
            return 2 if "error" in states else 1 if "matched" in states else 0
        return 0
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"{type(error).__name__}: {error}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
