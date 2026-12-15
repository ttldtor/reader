"""Check relative links in the Reader landing pages and user guides.

Usage: python tools/ci/check_docs.py
Checks local file targets in README.md, README.ru.md and docs/*.md, ignoring
external URLs and fragment validation. Reads only and writes no files. Exit 0
on success/help, 1 for a missing or escaping local target, 2 for bad arguments.

RU: проверяет локальные ссылки в README и документации без изменения файлов.
Коды: 0 — успех/справка; 1 — ошибка ссылки; 2 — неверные аргументы.
"""
from pathlib import Path
import argparse
import re
import sys
import urllib.parse

ROOT = Path(__file__).resolve().parents[2]


def main() -> int:
    # Keep bilingual help usable when the console encoding cannot represent it.
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="backslashreplace")
    argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter).parse_args()
    count = 0
    errors = []
    for path in [ROOT / "README.md", ROOT / "README.ru.md", *sorted((ROOT / "docs").glob("*.md"))]:
        text = path.read_text(encoding="utf-8-sig")
        for destination in re.findall(r"!?\[[^\]\n]+\]\(([^)\n]+)\)", text):
            value = destination.strip().split(' "')[0]
            parts = urllib.parse.urlsplit(value)
            if parts.scheme or not parts.path:
                continue
            target = (path.parent / urllib.parse.unquote(parts.path)).resolve()
            if not target.is_relative_to(ROOT) or not target.exists():
                errors.append(f"{path.relative_to(ROOT)}: {value}")
            count += 1
    if errors:
        print("\n".join(errors), file=sys.stderr)
        return 1
    print(f"Checked {count} local documentation links")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
