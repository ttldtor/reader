"""Assemble a portable Reader release directory and ZIP or tar.gz archive.

Usage: python tools/release/package.py --platform windows|linux --build DIR
 --sdk-root DIR --pugixml-source DIR --lexbor-source DIR --miniz-source DIR
 --stb-source DIR --output DIR --version X.Y.Z --commit SHA
Reads a completed Release build, verified Portals SDK and the actual four
FetchContent source directories. Creates a new output directory only, includes
all required license files, verifies their hashes inside the produced archive,
and smoke-checks --help/--inspect after unpacking into an isolated state dir.
Requires a native executable for the current host; no network or user state.
Exit 0 on success/help, 1 on packaging/provenance/smoke failure, 2 arguments.

RU: упаковывает готовую Release-сборку с полным набором лицензий и проверяет
запуск из свежего архива с изолированным каталогом состояния. Пути SDK и
исходников зависимостей обязательны и сверяются с CMakeCache. Выход 0 — успех
или справка; 1 — ошибка упаковки, происхождения или запуска; 2 — аргументы.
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
SAMPLE_FILES = (
    "demo.fb2",
    "native-graphics.md",
    "math-fractions.md",
    "math-prescripts.md",
    "math-integrals.md",
    "roots-matrices.md",
    "mermaid-trees.md",
    "chemistry.md",
    "phenol.md",
    "polyhydroxy.md",
    "integral-area.md",
    "sine-plot.md",
    "plot-expressions.md",
)
SDK_INFO = {
    "windows": "e391bcf3a9e689d5f6ece25d6f1173b4ef0b0a6fee9e4430f8ac20f1f1244795",
    "linux": "0456a21d6e6efab6895ecdf2a0215abdef71a283c3d6301a417359b68ab41f3b",
}
SDK_VERSION = "0.16.0"
SDK_COMMIT = "d114306a2123d22913aba175b2218d23a6398fa2"
# Exact upstream notice bytes from the revisions pinned in cmake/Dependencies.cmake.
EXTERNAL_NOTICES = {
    "pugixml": {"LICENSE.md": ("licenses/pugixml-LICENSE.md", "0d0b3772af2fa45628a548a3b34583707ebcc68bb6f83ec48ca273aab4a510f1")},
    "lexbor": {"LICENSE": ("licenses/lexbor-LICENSE", "7321caa1f366dfbebf799b6c6c2604772dbb12ef10ed6a6b7cbb384b3401c4dd"),
               "NOTICE": ("licenses/lexbor-NOTICE", "b87f965fd2eba846a0a502d633dd7e7a680b93de5c514c404c948ccf1e5c9dc7")},
    "miniz": {"LICENSE": ("licenses/miniz-LICENSE", "0115478d567121238cf6cc1c0c361926cf07a49d9e4c9e66da97fac6a01646b3"),
              "miniz.c": ("licenses/miniz-source/miniz.c", "f23204efee2bfaffb72a974d2e28c64c3c1d9787144b5c5890f129c465e467bd"),
              "miniz_tdef.c": ("licenses/miniz-source/miniz_tdef.c", "85b93205232d51d092f24041934d951f11f9edc02df1f475e8ceb7b281a1e7f6"),
              "miniz_tinfl.c": ("licenses/miniz-source/miniz_tinfl.c", "2296ebd21ef9af5ebbefd5b454d4bb67d8fb4af2d24945e7fb32114374f75a76"),
              "miniz_zip.c": ("licenses/miniz-source/miniz_zip.c", "b70e502c425e2a31146178c1466dccaf1874390009950774be2be9bd4ec908a9")},
    "stb": {"LICENSE": ("licenses/stb-LICENSE", "eb36e45c704dd0b59730115523e089b051852625b4db0a6fe76c991900af20e7")},
}
SDK_NOTICES = {
    "LICENSE.txt": "licenses/portals-LICENSE.txt",
    "code-language-data-LICENSE.txt": "licenses/portals-code-language-data-LICENSE.txt",
    "lexilla-runtime-LICENSE.txt": "licenses/portals-lexilla-runtime-LICENSE.txt",
    "lexilla-style-data-LICENSE.txt": "licenses/portals-lexilla-style-data-LICENSE.txt",
    "scintilla-runtime-LICENSE.txt": "licenses/portals-scintilla-runtime-LICENSE.txt",
    "utf8proc-LICENSE.md": "licenses/utf8proc-LICENSE.md",
    "textual-LICENSE.txt": "licenses/textual-LICENSE",
    "whatwg-encoding-LICENSE.txt": "licenses/whatwg-encoding-LICENSE",
    "pfr-LICENSE.txt": "licenses/pfr-LICENSE_1_0.txt",
    "lyra-LICENSE.txt": "licenses/lyra-LICENSE.txt",
    "monocypher-LICENCE.md": "licenses/monocypher-LICENCE.md",
}
DRAWING_NOTICES = ("LICENSE.txt", "LICENSE.stb", "OFL.txt", "provenance.json")
HYPHENATION_NOTICES = (
    "README.md", "LPPL-1.3c.txt", "upstream/hyph-ru.tex", "upstream/hyph-en-us.tex",
    "generated/ru.inc", "generated/en_us.inc", "generated/manifest.json", "tools/generate_hyphenation.py",
)
PROJECT_NOTICES = (
    "LICENSE.txt", "THIRD_PARTY_NOTICES.md", "licenses/CHMate-LICENSE.txt",
    "licenses/NotoSerif-OFL.txt", "licenses/OpenJPEG-LICENSE.txt",
    "licenses/compact-enc-det-LICENSE.txt", "licenses/Boost-LICENSE.txt", "licenses/djvu-rs-LICENSE.txt",
    "licenses/lexilla-LICENSE.txt", "licenses/libarchive-COPYING.txt", "licenses/libarchive-NOTICES.txt",
    "licenses/liblzma-COPYING.0BSD.txt", "licenses/liblzma-COPYING.txt", "licenses/mbedtls-APACHE-2.0.txt",
    "licenses/Unicode-LICENSE.txt", "licenses/scintilla-LICENSE.txt", "licenses/scite-LICENSE.txt",
    "libs/mobi/NOTICE.md", "libs/mobi/LICENSE.txt", "libs/mobi/licenses/foliate-js-LICENSE.txt",
    "src/syntax/NOTICE.md", "src/formats/djvu/NOTICE.md", "src/formats/chm/NOTICE.md",
    "patches/lexilla-dmis-in-place.patch",
)


def cmake_enabled(value: str) -> bool:
    """Interpret a cached CMake BOOL without assuming the ON spelling."""
    normalized = value.upper()
    return normalized not in {"", "0", "OFF", "NO", "FALSE", "N", "IGNORE", "NOTFOUND"} and not normalized.endswith("-NOTFOUND")


def digest(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def read_build_cache(build: Path, source: Path) -> dict[str, str]:
    """Reject wrong source/configuration before attributing a package."""
    lines = (build / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
    entries = dict(line.split("=", 1) for line in lines if "=" in line and not line.startswith(("#", "//")))
    values = {key.split(":", 1)[0]: value for key, value in entries.items()}
    if values.get("CMAKE_BUILD_TYPE") != "Release":
        raise ValueError("Build cache is not a single-config Release build")
    if Path(values.get("CMAKE_HOME_DIRECTORY", "")).resolve() != source.resolve():
        raise ValueError("Build cache belongs to another source checkout")
    if values.get("READER_PORTALS_PROVIDER") != "PACKAGE":
        raise ValueError("Release requires the pinned installed Portals SDK")
    return values


NATIVE_GRAPHICS_FEATURES = (
    "READER_ENABLE_NATIVE_MATH",
    "READER_ENABLE_NATIVE_DIAGRAMS",
    "READER_ENABLE_NATIVE_PLOTS",
    "READER_ENABLE_NATIVE_CHEMISTRY",
)


def native_graphics_features(cache: dict[str, str]) -> dict[str, bool]:
    """Record native drawing features from the actual configured build cache."""
    return {key: cmake_enabled(cache.get(key, "")) for key in NATIVE_GRAPHICS_FEATURES}


def verify_sdk(sdk: Path, platform: str, cache: dict[str, str]) -> dict:
    """Verify the fetch receipt, every installed file and the actual CMake SDK path."""
    if Path(cache.get("Portals_DIR", "")).resolve() != (sdk / "lib/cmake/Portals").resolve():
        raise ValueError("CMake Portals_DIR does not identify the supplied SDK")
    receipt = json.loads((sdk / "reader-portals-receipt.json").read_text(encoding="utf-8"))
    if (receipt.get("kind"), receipt.get("version"), receipt.get("source_commit"), receipt.get("archive_sha256")) != (
        platform, SDK_VERSION, SDK_COMMIT, SDK_INFO[platform]
    ):
        raise ValueError("Portals SDK provenance receipt does not match the pinned archive")
    files = receipt.get("files")
    if not isinstance(files, dict) or not files:
        raise ValueError("Portals SDK receipt has no file manifest")
    actual = {p.relative_to(sdk).as_posix() for p in sdk.rglob("*") if p.is_file()} - {"reader-portals-receipt.json"}
    if actual != set(files):
        raise ValueError("Portals SDK file inventory changed after fetch")
    for name, expected in files.items():
        if digest(sdk / name) != expected:
            raise ValueError(f"Portals SDK changed after verified fetch: {name}")
    if any(native_graphics_features(cache).values()):
        drawing_dir = cache.get("PortalsDrawing_DIR", "")
        if drawing_dir:
            if Path(drawing_dir).resolve() != (sdk / "lib/cmake/PortalsDrawing").resolve():
                raise ValueError("CMake PortalsDrawing_DIR does not identify the supplied SDK")
        else:
            # The pinned Portals package automatically imports its sibling drawing export.
            config = sdk / "lib/cmake/Portals/PortalsConfig.cmake"
            export = "lib/cmake/PortalsDrawing/PortalsDrawingTargets.cmake"
            provenance = "share/PortalsDrawing/licenses/provenance.json"
            text = config.read_text(encoding="utf-8")
            auto_import = ('set(Portals_drawing_FOUND ON)' in text and
                           'if(Portals_drawing_FOUND AND NOT TARGET portals::drawing)' in text and
                           'include("${CMAKE_CURRENT_LIST_DIR}/../PortalsDrawing/PortalsDrawingTargets.cmake")' in text)
            if not auto_import or export not in files or provenance not in files:
                raise ValueError("Pinned Portals SDK does not provide the automatic drawing import")
    return receipt


def verify_dependencies(build: Path, cache: dict[str, str], sources: dict[str, Path]) -> None:
    for key, source in sources.items():
        override = cache.get("FETCHCONTENT_SOURCE_DIR_" + key.upper(), "")
        expected = Path(override) if override else build / "_deps" / (key + "-src")
        if source.resolve() != expected.resolve():
            raise ValueError(f"{key} source does not match the actual CMake build")
        for filename, (_, expected_hash) in EXTERNAL_NOTICES[key].items():
            if digest(source / filename) != expected_hash:
                raise ValueError(f"Pinned {key} notice/source mismatch: {filename}")


def collect_notices(stage: Path, sdk: Path, sources: dict[str, Path], *, drawing: bool = False) -> dict[str, str]:
    """Copy explicit mandatory notices and return the SHA manifest for the archive."""
    required = {}
    def copy(source: Path, name: str, expected: str | None = None) -> None:
        actual = digest(source)
        if expected is not None and actual != expected:
            raise ValueError(f"Mandatory notice mismatch: {source}")
        target = stage / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
        required[name] = actual
    for name in PROJECT_NOTICES:
        copy(ROOT / name, name)
    for source_name, target_name in SDK_NOTICES.items():
        copy(sdk / "share/Portals/licenses" / source_name, target_name)
    for name in HYPHENATION_NOTICES:
        copy(sdk / "share/Portals/hyphenation" / name, "licenses/portals-hyphenation/" + name)
    if drawing:
        for name in DRAWING_NOTICES:
            copy(sdk / "share/PortalsDrawing/licenses" / name, "licenses/portals-drawing/" + name)
    for key, files in EXTERNAL_NOTICES.items():
        for source_name, (target_name, expected) in files.items():
            copy(sources[key] / source_name, target_name, expected)
    pdfium = ROOT / "licenses/pdfium-8244"
    files = sorted(path for path in pdfium.rglob("*") if path.is_file())
    if not files or not (pdfium / "manifest.json").is_file():
        raise ValueError("PDFium notice inventory is missing")
    for path in files:
        copy(path, path.relative_to(ROOT).as_posix())
    return required


def verify_archive(archive: Path, name: str, required: dict[str, str]) -> None:
    """Check every mandatory archived notice by name and byte digest."""
    expected = {name + "/" + path: value for path, value in required.items()}
    if zipfile.is_zipfile(archive):
        with zipfile.ZipFile(archive) as z:
            names = z.namelist()
            if any(names.count(path) != 1 for path in expected):
                raise ValueError("Archive missing or duplicating a required notice")
            for path, value in expected.items():
                if hashlib.sha256(z.read(path)).hexdigest() != value:
                    raise ValueError(f"Archived notice mismatch: {path}")
    else:
        with tarfile.open(archive, "r:gz") as t:
            for path, value in expected.items():
                members = [member for member in t.getmembers() if member.name == path and member.isfile()]
                if len(members) != 1:
                    raise ValueError(f"Archive missing or duplicating a required notice: {path}")
                with t.extractfile(members[0]) as stream:
                    if hashlib.file_digest(stream, "sha256").hexdigest() != value:
                        raise ValueError(f"Archived notice mismatch: {path}")


def main() -> int:
    # Keep bilingual help usable when the console encoding cannot represent it.
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--platform", choices=("windows", "linux"), required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--sdk-root", type=Path, required=True, help="Verified SDK directory used by this build")
    for dep in EXTERNAL_NOTICES:
        parser.add_argument("--" + dep + "-source", type=Path, required=True, help="Actual FetchContent " + dep + " source directory")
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
    cache = read_build_cache(args.build, ROOT)
    receipt = verify_sdk(args.sdk_root, args.platform, cache)
    sources = {key: getattr(args, key + "_source") for key in EXTERNAL_NOTICES}
    verify_dependencies(args.build, cache, sources)
    name = f"reader-v{args.version}-{args.platform}-x64"
    exe = "reader.exe" if args.platform == "windows" else "reader"
    dll = "pdfium.dll" if args.platform == "windows" else "libpdfium.so"
    args.output.mkdir(parents=True)
    stage = args.output / name
    stage.mkdir()
    for file in (exe, dll):
        shutil.copy2(args.build / file, stage / file)
    features = native_graphics_features(cache)
    required = collect_notices(stage, args.sdk_root, sources, drawing=any(features.values()))
    (stage / "samples").mkdir()
    for sample in SAMPLE_FILES:
        shutil.copy2(ROOT / "samples" / sample, stage / "samples" / sample)
    runtime_notices = args.build / "licenses/pdfium-8244"
    for file in (ROOT / "licenses/pdfium-8244").rglob("*"):
        if file.is_file() and digest(runtime_notices / file.relative_to(ROOT / "licenses/pdfium-8244")) != digest(file):
            raise ValueError("Build PDFium notices do not match the Reader notice manifest")
    provenance = {"reader_version": args.version, "reader_commit": args.commit, "portals_version": receipt["version"], "portals_commit": receipt["source_commit"], "portals_archive_sha256": receipt["archive_sha256"], "platform": args.platform, "architecture": "x64", "configuration": "Release", "features": features}
    (stage / "build-provenance.json").write_text(json.dumps(provenance, indent=2) + "\n")
    (stage / "required-notices.json").write_text(json.dumps(required, indent=2, sort_keys=True) + "\n")
    archive = args.output / (name + (".zip" if args.platform == "windows" else ".tar.gz"))
    if args.platform == "windows":
        with zipfile.ZipFile(archive, "x", compression=zipfile.ZIP_DEFLATED) as z:
            for file in sorted(stage.rglob("*")):
                if file.is_file():
                    z.write(file, file.relative_to(args.output).as_posix())
    else:
        with tarfile.open(archive, "x:gz") as t:
            t.add(stage, arcname=name)
    verify_archive(archive, name, required)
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
    archive_hash = digest(archive)
    (args.output / "SHA256SUMS").write_text(f"{archive_hash}  {archive.name}\n")
    print(f"Packaged and smoke checked {archive}: {archive_hash}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, ValueError, KeyError, TypeError, subprocess.SubprocessError, tarfile.TarError, zipfile.BadZipFile) as error:
        print(f"Release packaging failed: {error}", file=sys.stderr)
        raise SystemExit(1)
