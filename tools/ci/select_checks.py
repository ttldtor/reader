"""Select the Reader PR build from changed paths.

Usage: python tools/ci/select_checks.py --base COMMIT --head COMMIT --output FILE
Reads Git history and creates a new GitHub output file. keymap/preferences-only
changes build Reader plus focused affected tests; settings harness-only changes
run deterministic helper checks. Other code or build changes use full build and CTest. Documentation alone selects no native work.
No network, build or source changes. Exit 0 on success/help, 1 on Git/I/O error,
2 on invalid arguments. SHA references must exist locally.

RU: выбирает полный или ограниченный набор тестов по Git-разнице; ничего не
собирает. Создаёт выходной файл для CI. Коды: 0 — успех/справка; 1 — ошибка
Git или файлов; 2 — неверные аргументы.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DOC_PREFIXES = ("docs/", "licenses/")
KEYMAP_FILES = {
    "src/keymap.cpp", "src/preferences.cpp", "include/reader/keymap.hpp",
    "include/reader/preferences.hpp", "tests/keymap_tests.cpp", "tests/preferences_tests.cpp",
}
# Non-product CI and settings-harness inputs run helper checks only.
HARNESS_FILES = {
    'tests/reader_ui_smoke.py', 'tests/settings_smoke_contract_tests.py',
    '.github/workflows/debug-recovery.yml', 'tools/ci/select_checks.py',
    'tools/ci/test_release_helpers.py',
}
KEYMAP_TARGETS = ("reader", "reader_keymap_tests", "reader_preferences_tests", "reader_theme_tests", "reader_position_tests", "reader_portals_host_tests")
KEYMAP_TESTS = r"^(reader\.keymap|reader\.preferences|reader\.theme|reader\.positions|reader\.portals_host)$"


def select(paths: list[str]) -> str:
    code = [p for p in paths if not p.endswith(".md") and not p.startswith(DOC_PREFIXES)]
    if not code:
        return "none"
    if set(code) <= HARNESS_FILES:
        return 'none'
    if all(p in KEYMAP_FILES for p in code):
        return "keymap"
    return "full"


def main() -> int:
    # Keep bilingual help usable when the console encoding cannot represent it.
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--base", required=True, help="Base commit SHA")
    parser.add_argument("--head", required=True, help="Head commit SHA")
    parser.add_argument("--output", type=Path, required=True, help="New output file, usually GITHUB_OUTPUT")
    args = parser.parse_args()
    if not all(re.fullmatch(r"[0-9a-f]{40}", value) for value in (args.base, args.head)):
        parser.error("Base and head must be 40-character lowercase commit IDs")
    if args.base == "0" * 40:
        mode = "full"
    else:
        raw = subprocess.check_output(["git", "-C", str(ROOT), "diff", "--name-only", "--no-renames", "-z", args.base, args.head])
        mode = select([item.decode("utf-8") for item in raw.split(b"\0") if item])
    with args.output.open("a", encoding="utf-8") as output:
        output.write(f"mode={mode}\n")
        output.write(f"targets={' '.join(KEYMAP_TARGETS) if mode == 'keymap' else ''}\n")
        output.write(f"tests={KEYMAP_TESTS if mode == 'keymap' else ''}\n")
    print("Selected Reader checks:", mode)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, UnicodeError, subprocess.SubprocessError) as error:
        print(f"Impact selection failed: {error}", file=sys.stderr)
        raise SystemExit(1)
