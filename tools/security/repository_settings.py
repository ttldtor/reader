# Copyright (c) 2027 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Inspect GitHub repository security settings using read-only API calls.

Usage: python tools/security/repository_settings.py --repository OWNER/NAME --output NEW_JSON
Requires an already authenticated gh CLI. Sends only the repository name to
github.com using two GET requests. It does not retrieve secret values, scan
documents, change remote settings, or print API response bodies or credentials.
Creates a new JSON report without overwriting an existing file. Missing permissions,
unavailable features and failed requests are reported as unknown, never enabled.
Exit 0 all three protections observed enabled/help, 1 disabled/unknown/I/O failure,
2 invalid arguments. --help works without gh or repository input.

RU: только чтение состояния secret scanning, push protection и private reporting.
Нужен авторизованный gh. Создаёт новый JSON, не меняет настройки и не читает секреты.
Коды 0 — все три защиты включены/справка, 1 — выключено/неизвестно/ошибка,
2 — неверные аргументы.
"""
from __future__ import annotations

import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import re
import subprocess
import sys


def read_api(endpoint):
    """Return parsed metadata or None, discarding untrusted API error text."""
    try:
        result = subprocess.run(
            ["gh", "api", "--hostname", "github.com", "--method", "GET", endpoint],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, timeout=30, check=False,
        )
        if result.returncode:
            return None
        value = json.loads(result.stdout)
        return value if isinstance(value, dict) else None
    except (OSError, subprocess.TimeoutExpired, ValueError):
        return None


def inspect(repository, read=read_api):
    metadata = read(f"repos/{repository}")
    reporting = read(f"repos/{repository}/private-vulnerability-reporting")
    security = (metadata or {}).get("security_and_analysis") or {}

    def state(name):
        value = security.get(name)
        status = value.get("status") if isinstance(value, dict) else None
        return status if status in ("enabled", "disabled") else "unknown"

    private = (reporting or {}).get("enabled")
    return {
        "repository": repository,
        "observed_utc": datetime.now(timezone.utc).isoformat(),
        "secret_scanning": state("secret_scanning"),
        "secret_scanning_push_protection": state("secret_scanning_push_protection"),
        "private_vulnerability_reporting": "enabled" if private is True else "disabled" if private is False else "unknown",
        "scope": "Read-only metadata, no secret contents or documents requested",
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--repository", required=True, help="GitHub OWNER/NAME")
    parser.add_argument("--output", required=True, type=Path, help="New JSON report, existing file is rejected")
    args = parser.parse_args()
    if not re.fullmatch(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+", args.repository):
        parser.error("Repository must have the form OWNER/NAME")
    if args.output.exists():
        parser.error("Output already exists")
    try:
        report = inspect(args.repository)
        with args.output.open("x", encoding="utf-8") as output:
            json.dump(report, output, indent=2)
            output.write("\n")
        keys = ("secret_scanning", "secret_scanning_push_protection", "private_vulnerability_reporting")
        for key in keys:
            print(f"{key}={report[key]}")
        return 0 if all(report[key] == "enabled" for key in keys) else 1
    except OSError as error:
        print(f"{type(error).__name__}: cannot write security settings report", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
