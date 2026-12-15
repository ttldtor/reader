"""Fetch the pinned official Microsoft.Windows.Console.ConPTY x64 runtime for Reader CI."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import stat
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

PACKAGE_ID = "Microsoft.Windows.Console.ConPTY"
PACKAGE_VERSION = "1.25.261109001"
ARCHIVE_NAME = f"{PACKAGE_ID.lower()}.{PACKAGE_VERSION}.nupkg"
ARCHIVE_URL = (
    "https://api.nuget.org/v3-flatcontainer/"
    f"{PACKAGE_ID.lower()}/{PACKAGE_VERSION}/{ARCHIVE_NAME}"
)
PACKAGE_SHA256 = "3d77f535df848e44225c2a8912ac844fecb23f3057732b639f3034b587496f09"
TARGETS = {
    "runtimes/win-x64/native/conpty.dll": (
        "conpty.dll",
        119608,
        "e971856f89748dc3b458125e9afdd79b5e9574a7c937676116d3cbbd3b71f492",
    ),
    "build/native/runtimes/x64/OpenConsole.exe": (
        "OpenConsole.exe",
        1089336,
        "b17e48b07ef153b420f0a6e178bacd31fb4c3390e21ae746586213fc0719a775",
    ),
}
RECEIPT_NAME = "reader-conpty-receipt.json"
MAX_ARCHIVE_BYTES = 16 * 1024 * 1024
MAX_MEMBER_BYTES = 8 * 1024 * 1024
MAX_EXTRACTED_BYTES = 16 * 1024 * 1024
DOWNLOAD_TIMEOUT_SECONDS = 120

HELP_TEXT = f"""Fetch the SHA-256-pinned Microsoft.Windows.Console.ConPTY {PACKAGE_VERSION} x64 runtime for Reader CI.

Usage: python tools/ci/fetch_conpty.py OUTPUT [--archive FILE]

Creates a new directory OUTPUT with the two co-located x64 runtime files and a
small provenance receipt:
  runtimes/win-x64/native/conpty.dll -> OUTPUT/conpty.dll
  build/native/runtimes/x64/OpenConsole.exe -> OUTPUT/OpenConsole.exe
  OUTPUT/{RECEIPT_NAME}

OUTPUT must not already exist; its parent directory must already exist.

Options:
  --archive FILE  use an existing local package instead of downloading. The
                  default is the pinned official NuGet URL:
                  {ARCHIVE_URL}

Verification and limits:
  The complete package SHA-256 is verified before the zip is opened. Only the
  two exact x64 paths are extracted; paths are matched literally. Missing or
  duplicate target entries, symlinks/non-regular selected entries, and member
  path/size/hash mismatches are rejected. Other archive entries are ignored.
  Limits: package <= {MAX_ARCHIVE_BYTES} bytes ({MAX_ARCHIVE_BYTES // (1024 * 1024)} MiB), each member <= {MAX_MEMBER_BYTES} bytes ({MAX_MEMBER_BYTES // (1024 * 1024)} MiB),
  extracted data <= {MAX_EXTRACTED_BYTES} bytes ({MAX_EXTRACTED_BYTES // (1024 * 1024)} MiB). No global installation, search path,
  or registry changes are made.

Output:
  OUTPUT/conpty.dll, OUTPUT/OpenConsole.exe, and OUTPUT/{RECEIPT_NAME}
  (JSON with package name/version, archive URL/SHA-256, and member
  paths/sizes/SHA-256).

Side effects:
  Reads --archive in place without copying or moving it, or downloads the
  default package to a temporary file. Creates OUTPUT only after all checks
  pass. On failure removes only its own temporary staging directory; existing
  files and directories are never modified or removed.

Exit codes:
  0 success or --help; 1 I/O, digest, archive, validation, or output error;
  2 invalid command-line arguments.

RU: Загружает закреплённый официальный пакет Microsoft.Windows.Console.ConPTY
{PACKAGE_VERSION} (x64) и создаёт новый каталог OUTPUT с conpty.dll,
OpenConsole.exe и JSON-квитанцией {RECEIPT_NAME}. --archive FILE использует
локальный пакет (по умолчанию — официальный URL NuGet выше). SHA-256 всего
пакета проверяется до открытия zip; проверяются пути, дубликаты, размеры,
хеши и отсутствие ссылок. Лимиты: пакет до {MAX_ARCHIVE_BYTES // (1024 * 1024)} МиБ, файл до {MAX_MEMBER_BYTES // (1024 * 1024)} МиБ,
всего до {MAX_EXTRACTED_BYTES // (1024 * 1024)} МиБ. Коды возврата: 0 — успех/справка;
1 — ошибка ввода-вывода, хеша, архива, проверки или OUTPUT; 2 — неверные
аргументы. Побочные эффекты: чтение/временная загрузка архива, создание только
нового OUTPUT после проверок; существующие файлы и каталоги не изменяются и
не удаляются.
"""


def _hash_file(path: Path, maximum: int) -> tuple[str, int]:
    hasher = hashlib.sha256()
    size = 0
    with path.open("rb") as stream:
        while True:
            chunk = stream.read(1024 * 1024)
            if not chunk:
                break
            size += len(chunk)
            if size > maximum:
                raise ValueError(f"Archive exceeds size limit of {maximum} bytes: {path}")
            hasher.update(chunk)
    return hasher.hexdigest(), size


def verify_archive(archive: Path) -> str:
    if not archive.is_file():
        raise FileNotFoundError(f"Archive file not found: {archive}")
    digest, _ = _hash_file(archive, MAX_ARCHIVE_BYTES)
    if digest != PACKAGE_SHA256:
        raise ValueError(f"Archive SHA-256 mismatch: expected {PACKAGE_SHA256}, got {digest}")
    return digest


def download_archive(destination: Path) -> None:
    request = urllib.request.Request(ARCHIVE_URL, headers={"User-Agent": "reader-ci-conpty-fetch"})
    with urllib.request.urlopen(request, timeout=DOWNLOAD_TIMEOUT_SECONDS) as response:
        headers = getattr(response, "headers", None)
        length = headers.get("Content-Length") if headers is not None else None
        if length is not None:
            try:
                declared_size = int(length)
            except (TypeError, ValueError):
                declared_size = None
            if declared_size is not None and declared_size > MAX_ARCHIVE_BYTES:
                raise ValueError(f"Downloaded package exceeds size limit of {MAX_ARCHIVE_BYTES} bytes")
        written = 0
        with destination.open("xb") as target:
            while True:
                chunk = response.read(64 * 1024)
                if not chunk:
                    break
                written += len(chunk)
                if written > MAX_ARCHIVE_BYTES:
                    raise ValueError(f"Downloaded package exceeds size limit of {MAX_ARCHIVE_BYTES} bytes")
                target.write(chunk)


def _safe_output_name(name: str) -> bool:
    return (
        bool(name)
        and name not in (".", "..")
        and "/" not in name
        and "\\" not in name
        and ":" not in name
        and "\x00" not in name
    )


def _validate_member(info: zipfile.ZipInfo) -> None:
    mode = info.external_attr >> 16
    if stat.S_ISLNK(mode):
        raise ValueError(f"Symlink archive member not allowed: {info.filename}")
    if info.is_dir() or stat.S_ISDIR(mode):
        raise ValueError(f"Archive member is a directory: {info.filename}")
    if stat.S_IFMT(mode) not in (0, stat.S_IFREG):
        raise ValueError(f"Unsupported archive member type: {info.filename}")
    if info.flag_bits & 0x1:
        raise ValueError(f"Encrypted archive member not allowed: {info.filename}")


def extract(archive: Path, destination: Path) -> dict[str, dict[str, object]]:
    if not destination.is_dir():
        raise NotADirectoryError(f"Extraction destination is not a directory: {destination}")
    with zipfile.ZipFile(archive) as source:
        selected: dict[str, zipfile.ZipInfo] = {}
        for entry in source.infolist():
            if entry.filename not in TARGETS:
                continue
            if entry.filename in selected:
                raise ValueError(f"Duplicate archive member: {entry.filename}")
            _validate_member(entry)
            selected[entry.filename] = entry
        for member in TARGETS:
            if member not in selected:
                raise ValueError(f"Archive missing required member: {member}")
        files: dict[str, dict[str, object]] = {}
        extracted_bytes = 0
        for member, (output_name, expected_size, expected_sha256) in TARGETS.items():
            if not _safe_output_name(output_name):
                raise ValueError(f"Invalid output member name: {output_name}")
            if output_name in files:
                raise ValueError(f"Duplicate output member name: {output_name}")
            if expected_size < 0 or expected_size > MAX_MEMBER_BYTES:
                raise ValueError(f"Pinned member size exceeds limit of {MAX_MEMBER_BYTES} bytes: {member}")
            extracted_bytes += expected_size
            if extracted_bytes > MAX_EXTRACTED_BYTES:
                raise ValueError(f"Extracted size exceeds limit of {MAX_EXTRACTED_BYTES} bytes")
            entry = selected[member]
            if entry.file_size != expected_size:
                raise ValueError(f"Archive member size mismatch: {member}")
            destination_path = destination / output_name
            hasher = hashlib.sha256()
            written = 0
            with source.open(entry) as src, destination_path.open("xb") as dst:
                while True:
                    chunk = src.read(64 * 1024)
                    if not chunk:
                        break
                    written += len(chunk)
                    if written > expected_size or written > MAX_MEMBER_BYTES:
                        raise ValueError(f"Archive member size mismatch: {member}")
                    hasher.update(chunk)
                    dst.write(chunk)
            if written != expected_size:
                raise ValueError(f"Archive member size mismatch: {member}")
            actual_sha256 = hasher.hexdigest()
            if actual_sha256 != expected_sha256:
                raise ValueError(f"Archive member SHA-256 mismatch: {member}: {actual_sha256}")
            files[output_name] = {
                "archive_path": member,
                "size": expected_size,
                "sha256": expected_sha256,
            }
        return files


def _install_archive(archive: Path, output: Path) -> str:
    archive_sha256 = verify_archive(archive)
    if os.path.lexists(output):
        raise FileExistsError(f"Output already exists: {output}")
    # Extract beside the destination, then rename only a fully verified tree.
    with tempfile.TemporaryDirectory(dir=output.parent, prefix=".conpty-") as staging_name:
        staging = Path(staging_name)
        files = extract(archive, staging)
        receipt = {
            "package": PACKAGE_ID,
            "version": PACKAGE_VERSION,
            "archive_url": ARCHIVE_URL,
            "archive_sha256": archive_sha256,
            "files": files,
        }
        with (staging / RECEIPT_NAME).open("x", encoding="utf-8") as stream:
            stream.write(json.dumps(receipt, indent=2) + "\n")
        if os.path.lexists(output):
            raise FileExistsError(f"Output already exists: {output}")
        staging.rename(output)
    return archive_sha256


def main(argv: list[str] | None = None) -> int:
    # Keep bilingual help usable when the console encoding cannot represent it.
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(
        description=HELP_TEXT,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("output", type=Path, help="New output directory; must not exist; parent must exist")
    parser.add_argument(
        "--archive",
        type=Path,
        help="Existing local package; default downloads the pinned official NuGet URL",
    )
    args = parser.parse_args(argv)
    output: Path = args.output
    if os.path.lexists(output):
        raise FileExistsError(f"Output already exists: {output}")
    parent = output.parent
    if not parent.is_dir():
        raise ValueError(f"Output parent must be an existing directory: {parent}")
    if args.archive is not None:
        _install_archive(args.archive, output)
    else:
        with tempfile.TemporaryDirectory(prefix="reader-conpty-") as temporary:
            archive = Path(temporary) / ARCHIVE_NAME
            download_archive(archive)
            _install_archive(archive, output)
    print(f"ConPTY {PACKAGE_VERSION} x64 runtime: {PACKAGE_SHA256}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError, zipfile.BadZipFile) as error:
        print(f"ConPTY fetch failed: {error}", file=sys.stderr)
        raise SystemExit(1)
