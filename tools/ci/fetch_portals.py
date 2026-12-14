"""Fetch one SHA-256-pinned Portals 0.8.1 release archive for Reader CI.

Usage: python tools/ci/fetch_portals.py KIND OUTPUT [--archive FILE]
KIND is windows, linux or source. OUTPUT must not exist. Source installs the
complete verified source archive; SDK kinds extract only install/ and omit the
bundled generated documentation/examples. Requires network unless --archive is
provided. Exit 0 on success/help, 1 for I/O, hash or unsafe archive errors,
2 for invalid arguments. Writes only the requested output and a temporary file.

RU: загружает проверенный SHA-256 архив SDK или исходников Portals 0.8.1.
Результат — новый каталог OUTPUT; --archive использует локальный архив.
Коды: 0 — успех/справка; 1 — ошибка ввода, хеша или архива; 2 — аргументы.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import sys
import tarfile
import tempfile
import urllib.request
import zipfile
from pathlib import Path, PurePosixPath

ASSETS = {
    "windows": ("portals-v0.8.1-windows-x64-release.zip", "feedebe07ed5c249e04a90f1ad0b4e0026e11a2077c3289243506d11b61692da", "portals-mvp-windows-x64-release/install"),
    "linux": ("portals-v0.8.1-linux-x64-release.tar.gz", "60047b3bec78d0129bd0c3ff7209cf349b16f280510d07c094abe5db16b01fbe", "portals-mvp-linux-x64-release/install"),
    "source": ("portals-v0.8.1-source.tar.gz", "b170b5722a2bc130441128460bcf6f2817dd8b1ec545c9098b6e3e792f83a0e8", "portals-v0.8.1"),
}
BASE = "https://github.com/ttldtor/portals/releases/download/v0.8.1/"


def select(name: str, prefix: str) -> Path | None:
    path = PurePosixPath(name)
    root = PurePosixPath(prefix)
    if path.is_absolute() or ".." in path.parts or "\\" in name or any(":" in part for part in path.parts):
        raise ValueError(f"Unsafe archive member: {name}")
    if not path.is_relative_to(root):
        return None
    relative = path.relative_to(root)
    return Path(*relative.parts) if relative.parts else None


def extract(archive: Path, kind: str, output: Path) -> None:
    prefix = ASSETS[kind][2]
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as source:
            for entry in source.infolist():
                path = select(entry.filename, prefix)
                if path is None or entry.is_dir():
                    continue
                if (entry.external_attr >> 16) & 0o170000 == 0o120000:
                    raise ValueError(f"Unexpected link: {entry.filename}")
                dest = output / path
                dest.parent.mkdir(parents=True, exist_ok=True)
                with source.open(entry) as src, dest.open("xb") as dst:
                    shutil.copyfileobj(src, dst)
    else:
        with tarfile.open(archive, "r:gz") as source:
            for entry in source:
                path = select(entry.name, prefix)
                if path is None or entry.isdir():
                    continue
                if not entry.isfile():
                    raise ValueError(f"Unexpected archive member: {entry.name}")
                dest = output / path
                dest.parent.mkdir(parents=True, exist_ok=True)
                with source.extractfile(entry) as src, dest.open("xb") as dst:
                    shutil.copyfileobj(src, dst)
    expected = output / ("CMakeLists.txt" if kind == "source" else "lib/cmake/Portals/PortalsConfig.cmake")
    if not expected.is_file():
        raise ValueError(f"Archive missing required file: {expected}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("kind", choices=ASSETS)
    parser.add_argument("output", type=Path, help="New output directory; must not exist")
    parser.add_argument("--archive", type=Path, help="Existing archive; otherwise download the official release")
    args = parser.parse_args()
    name, digest, _ = ASSETS[args.kind]
    if args.output.exists():
        raise FileExistsError(args.output)
    with tempfile.TemporaryDirectory(prefix="reader-portals-") as temporary:
        archive = args.archive or (Path(temporary) / name)
        if not args.archive:
            with urllib.request.urlopen(BASE + name, timeout=120) as src, archive.open("wb") as dst:
                shutil.copyfileobj(src, dst)
        with archive.open("rb") as stream:
            actual = hashlib.file_digest(stream, "sha256").hexdigest()
        if actual != digest:
            raise ValueError(f"Archive hash mismatch: {actual}")
        # Extract beside the destination, then rename only a fully verified tree.
        with tempfile.TemporaryDirectory(dir=args.output.parent, prefix=".portals-") as staging:
            extract(archive, args.kind, Path(staging))
            if args.kind != "source":
                files = {}
                for path in sorted(Path(staging).rglob("*")):
                    if path.is_file():
                        with path.open("rb") as stream:
                            files[path.relative_to(staging).as_posix()] = hashlib.file_digest(stream, "sha256").hexdigest()
                receipt = {"kind": args.kind, "version": "0.8.1", "source_commit": "a55afd912292fe43700db090d11ca34543a6ef8c", "archive_sha256": digest, "files": files}
                (Path(staging) / "reader-portals-receipt.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
            Path(staging).rename(args.output)
    print(f"Portals 0.8.1 {args.kind}: {digest}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, tarfile.TarError, zipfile.BadZipFile) as error:
        print(f"Portals fetch failed: {error}", file=sys.stderr)
        raise SystemExit(1)
