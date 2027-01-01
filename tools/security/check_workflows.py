# Copyright (c) 2027 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check workflow supply-chain policy without running workflows.

Usage: python tools/security/check_workflows.py [--root DIRECTORY]
Default root is this checkout. Reads .github/workflows, composite actions and
.github/security-permissions.json. Requires the hash-pinned PyYAML dependency in
tools/security/requirements.txt. Checks full action pins, checkout credentials,
read-only defaults and explicitly allowed job-level write permissions. Does not
inspect action internals or remote settings. Writes no files, uses no network.
Exit 0 pass/help, 1 policy/YAML/I/O/dependency failure, 2 invalid arguments.

RU: проверяет SHA-пины Actions, сохранение credentials и разрешения workflows.
Читает только локальные файлы. Справка работает без YAML-зависимости.
Коды 0 — успех/справка, 1 — нарушение/ошибка, 2 — неверные аргументы.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[2]
ACTION_PIN = re.compile(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_./-]+@[0-9a-f]{40}\Z")
IMAGE_PIN = re.compile(r"docker://[^@\s]+@sha256:[0-9a-f]{64}\Z")


def load_yaml(text):
    """Parse real YAML and reject duplicate keys that can conceal policy values."""
    import yaml

    class UniqueLoader(yaml.BaseLoader):
        pass

    def unique_mapping(loader, node):
        mapping = {}
        for key_node, value_node in node.value:
            key = loader.construct_object(key_node)
            if not isinstance(key, str) or key in mapping:
                raise ValueError(f"Duplicate or unsupported YAML mapping key: {key!r}")
            mapping[key] = loader.construct_object(value_node)
        return mapping

    UniqueLoader.add_constructor("tag:yaml.org,2002:map", unique_mapping)
    return yaml.load(text, Loader=UniqueLoader)


def walk_actions(value):
    """Yield action step mappings in workflow jobs and composite actions."""
    if isinstance(value, dict):
        if "uses" in value:
            yield value
        for child in value.values():
            yield from walk_actions(child)
    elif isinstance(value, list):
        for child in value:
            yield from walk_actions(child)


def permission_writes(value):
    if not isinstance(value, dict):
        raise ValueError("Permissions must be an explicit mapping")
    if any(v not in ("read", "write", "none") for v in value.values()):
        raise ValueError("Unsupported permission value")
    return {key for key, access in value.items() if access == "write"}


def check_document(document, path, allowed_writes, *, workflow):
    errors = []
    if not isinstance(document, dict):
        return [f"{path}: expected a YAML mapping"]
    if workflow:
        try:
            defaults = document.get("permissions")
            if permission_writes(defaults) or defaults.get("contents") != "read":
                errors.append(f"{path}: default permissions must include contents read and no writes")
            jobs = document.get("jobs")
            if not isinstance(jobs, dict):
                raise ValueError("Expected jobs mapping")
            for name, job in jobs.items():
                if not isinstance(job, dict):
                    raise ValueError(f"Expected job mapping: {name}")
                permissions = job.get("permissions", defaults)
                writes = permission_writes(permissions)
                allowed = set(allowed_writes.get(path + "/" + name, []))
                if writes - allowed:
                    errors.append(f"{path}/{name}: unapproved writes {sorted(writes - allowed)}")
                for step in walk_actions(job):
                    uses = step.get("uses", "")
                    if isinstance(uses, str) and uses.startswith("actions/attest@"):
                        required = {"id-token", "attestations"}
                        if not required <= writes:
                            errors.append(f"{path}/{name}: attestation requires scoped token and attestation writes")
        except ValueError as error:
            errors.append(f"{path}: {error}")
    for step in walk_actions(document):
        uses = step["uses"]
        if not isinstance(uses, str):
            errors.append(f"{path}: uses must be a literal action reference")
            continue
        if uses.startswith("./"):
            parts = uses.split("/")
            if ".." in parts or "\\" in uses:
                errors.append(f"{path}: local action path escapes checkout")
        elif not ACTION_PIN.fullmatch(uses) and not IMAGE_PIN.fullmatch(uses):
            errors.append(f"{path}: action reference must use a complete commit/digest: {uses}")
        if uses.startswith("actions/checkout@"):
            inputs = step.get("with")
            if not isinstance(inputs, dict) or inputs.get("persist-credentials") != "false":
                errors.append(f"{path}: checkout must set persist-credentials to false")
    return errors


def check_root(root):
    policy = json.loads((root / ".github/security-permissions.json").read_text(encoding="utf-8"))
    if not isinstance(policy, dict) or any(
        not isinstance(value, list) or not all(isinstance(item, str) for item in value)
        for value in policy.values()
    ):
        raise ValueError("Permission policy must map workflow/job names to permission lists")
    files = sorted(set((root / ".github/workflows").glob("*.y*ml")))
    files += sorted(set((root / ".github/actions").glob("**/action.y*ml")))
    if not files:
        raise ValueError("No workflow or composite action files found")
    errors = []
    for path in files:
        relative = path.relative_to(root).as_posix()
        try:
            document = load_yaml(path.read_text(encoding="utf-8-sig"))
            errors += check_document(document, relative, policy, workflow="/workflows/" in relative)
        except (ValueError, TypeError) as error:
            errors.append(f"{relative}: {error}")
    return files, errors


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--root", type=Path, default=ROOT, help="Checkout root, default this checkout")
    args = parser.parse_args()
    try:
        files, errors = check_root(args.root.resolve())
        if errors:
            print("\n".join(errors), file=sys.stderr)
            return 1
        print(f"Checked {len(files)} workflow/composite action files")
        return 0
    except Exception as error:
        print(f"{type(error).__name__}: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
