"""Assemble a portable Reader release directory and ZIP or tar.gz archive.

Usage: python tools/release/package.py --platform windows|linux --build DIR
       --output DIR --version X.Y.Z --commit SHA
Reads a completed Release build and the repository's license/notice/sample files;
creates new output only, checks packaged --help/--inspect with isolated HOME and
state, and writes archive, SHA256SUMS and JSON provenance. Does not access network
or the user's Reader state. Requires a native executable for the current host.

RU: упаковывает готовую Release-сборку с лицензиями и проверяет запуск из
свежераспакованного архива с изолированным каталогом состояния. Выход 0 —
успех или справка; 1 — ошибка упаковки или запуска; 2 — неверные аргументы.
Exits 0 on success/help, 1 on packaging or smoke failure, 2 on invalid arguments.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


def check_build_cache(build: Path, source: Path) -> None:
    """Reject wrong source/configuration before attributing a package."""
    lines = (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    entries = dict(line.split("=", 1) for line in lines if "=" in line and not line.startswith(("#", "//")))
    if entries.get("CMAKE_BUILD_TYPE:STRING") != "Release":
        raise ValueError("Build cache is not a single-config Release build")
    if Path(entries.get("CMAKE_HOME_DIRECTORY:INTERNAL", "")).resolve() != source.resolve():
        raise ValueError("Build cache belongs to another source checkout")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--platform", choices=("windows", "linux"), required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="New output directory")
    parser.add_argument("--version", required=True, help="Release version X.Y.Z")
    parser.add_argument("--commit", required=True, help="Exact 40-character source commit")
    args = parser.parse_args()
    if not re.fullmatch(r"\d+\.\d+\.\d+", args.version) or not re.fullmatch(r"[0-9a-f]{40}", args.commit):
        parser.error("Expected X.Y.Z version and lowercase 40-character commit")
    if args.output.exists():
        raise FileExistsError(args.output)
    actual = subprocess.check_output(["git", "-C", str(ROOT), "rev-parse", "HEAD"], text=True).strip()
    if actual != args.commit:
        raise ValueError("Build source HEAD does not match the requested commit")
    check_build_cache(args.build, ROOT)
    name = f"reader-v{args.version}-{args.platform}-x64"
    exe = "reader.exe" if args.platform == "windows" else "reader"
    dll = "pdfium.dll" if args.platform == "windows" else "libpdfium.so"
    args.output.mkdir(parents=True)
    stage = args.output / name
    stage.mkdir()
    for file in (exe, dll):
        shutil.copy2(args.build / file, stage / file)
    for file in ("LICENSE.txt", "THIRD_PARTY_NOTICES.md"):
        shutil.copy2(ROOT / file, stage / file)
    for directory in ("licenses", "patches"):
        shutil.copytree(ROOT / directory, stage / directory)
    for file in ("libs/mobi/NOTICE.md", "libs/mobi/LICENSE.txt", "src/syntax/NOTICE.md", "src/formats/djvu/NOTICE.md", "src/formats/chm/NOTICE.md", "libs/mobi/licenses/foliate-js-LICENSE.txt"):
        target = stage / file
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ROOT / file, target)
    (stage / "samples").mkdir()
    shutil.copy2(ROOT / "samples/demo.fb2", stage / "samples/demo.fb2")
    # The exact PDFium notices copied by the build accompany its binary runtime.
    shutil.copytree(args.build / "licenses/pdfium-8179", stage / "licenses/pdfium-8179", dirs_exist_ok=True)
    provenance = {"reader_version": args.version, "reader_commit": args.commit, "portals_version": "0.8.1", "portals_commit": "a55afd912292fe43700db090d11ca34543a6ef8c", "platform": args.platform, "architecture": "x64", "configuration": "Release"}
    (stage / "build-provenance.json").write_text(json.dumps(provenance, indent=2) + "\n")
    archive = args.output / (name + (".zip" if args.platform == "windows" else ".tar.gz"))
    if args.platform == "windows":
        with zipfile.ZipFile(archive, "x", compression=zipfile.ZIP_DEFLATED) as z:
            for file in sorted(stage.rglob("*")):
                if file.is_file():
                    z.write(file, file.relative_to(args.output).as_posix())
    else:
        with tarfile.open(archive, "x:gz") as t:
            t.add(stage, arcname=name)
    # Exercise the actual archive after extraction into a fresh environment.
    with tempfile.TemporaryDirectory(prefix="reader-package-smoke-") as temporary:
        unpack = Path(temporary) / "unpack"
        unpack.mkdir()
        if args.platform == "windows":
            with zipfile.ZipFile(archive) as z:
                z.extractall(unpack)
        else:
            with tarfile.open(archive, "r:gz") as t:
                t.extractall(unpack, filter="data")
        installed = unpack / name
        env = os.environ.copy()
        env.update({"HOME": temporary, "USERPROFILE": temporary, "LOCALAPPDATA": temporary, "XDG_STATE_HOME": temporary})
        for command in ([str(installed / exe), "--help"], [str(installed / exe), "--inspect", str(installed / "samples/demo.fb2")]):
            subprocess.run(command, cwd=temporary, env=env, check=True, timeout=60, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    with archive.open("rb") as stream:
        digest = hashlib.file_digest(stream, "sha256").hexdigest()
    (args.output / "SHA256SUMS").write_text(f"{digest}  {archive.name}\n")
    print(f"Packaged and smoke checked {archive}: {digest}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        print(f"Release packaging failed: {error}", file=sys.stderr)
        raise SystemExit(1)
