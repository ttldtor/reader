"""Focused offline tests for tools/ci/fetch_conpty.py.

Usage: python tools/ci/test_fetch_conpty.py
Uses synthetic archives and mocked pins in OS temporary directories; never
downloads, executes native runtime binaries, or touches repository state.
Exit 0 on success, 1 on test failure.
"""

from __future__ import annotations

import hashlib
import importlib.util
import io
import json
import stat
import subprocess
import sys
import tempfile
import unittest
import warnings
import zipfile
from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve().parent
SPEC = importlib.util.spec_from_file_location("reader_fetch_conpty", HERE / "fetch_conpty.py")
fetch = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(fetch)

CONPTY_MEMBER = "runtimes/win-x64/native/conpty.dll"
OPENCONSOLE_MEMBER = "build/native/runtimes/x64/OpenConsole.exe"
CONPTY_BYTES = b"fixture-conpty-dll-content"
OPENCONSOLE_BYTES = b"fixture-openconsole-exe-content"


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def make_archive(path: Path, entries: list[tuple[str | zipfile.ZipInfo, bytes]]) -> None:
    with warnings.catch_warnings():
        warnings.simplefilter("ignore", UserWarning)
        with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            for entry, data in entries:
                archive.writestr(entry, data)


class FetchConptyTests(unittest.TestCase):
    def setUp(self):
        patcher = mock.patch.object(
            fetch.urllib.request,
            "urlopen",
            side_effect=AssertionError("network is forbidden in tests"),
        )
        self.urlopen = patcher.start()
        self.addCleanup(patcher.stop)

    def fixture_targets(self, conpty: bytes = CONPTY_BYTES, openconsole: bytes = OPENCONSOLE_BYTES):
        return {
            CONPTY_MEMBER: ("conpty.dll", len(conpty), digest(conpty)),
            OPENCONSOLE_MEMBER: ("OpenConsole.exe", len(openconsole), digest(openconsole)),
        }

    def patch_pins(self, archive: Path, targets=None, archive_digest=None):
        actual = digest(archive.read_bytes())
        return mock.patch.multiple(
            fetch,
            PACKAGE_SHA256=actual if archive_digest is None else archive_digest,
            TARGETS=self.fixture_targets() if targets is None else targets,
        )

    def test_help_is_side_effect_free_and_requires_no_inputs(self):
        stdout = io.StringIO()
        with redirect_stdout(stdout), self.assertRaises(SystemExit) as raised:
            fetch.main(["--help"])
        self.assertEqual(raised.exception.code, 0)
        text = stdout.getvalue()
        for expected in (
            "Microsoft.Windows.Console.ConPTY",
            "Usage:",
            "--archive",
            fetch.ARCHIVE_URL,
            "Output:",
            "Side effects:",
            "Exit codes:",
            "RU:",
            "SHA-256",
        ):
            self.assertIn(expected, text)
        self.urlopen.assert_not_called()
        with tempfile.TemporaryDirectory() as temporary:
            process = subprocess.run(
                [sys.executable, "-E", str(HERE / "fetch_conpty.py"), "--help"],
                cwd=temporary,
                capture_output=True,
                timeout=20,
            )
            self.assertEqual(process.returncode, 0, process.stderr.decode(errors="replace"))
            self.assertIn(b"Microsoft.Windows.Console.ConPTY", process.stdout)
            bootstrap = "import runpy,sys; sys.stdout.reconfigure(encoding='cp1252'); sys.argv=[sys.argv[1], '--help']; runpy.run_path(sys.argv[0], run_name='__main__')"
            restricted = subprocess.run([sys.executable, "-E", "-c", bootstrap, str(HERE / "fetch_conpty.py")], cwd=temporary, capture_output=True, timeout=20)
            self.assertEqual(restricted.returncode, 0, restricted.stderr.decode(errors="replace"))
            self.assertIn(b"Microsoft.Windows.Console.ConPTY", restricted.stdout)
            self.assertEqual(list(Path(temporary).iterdir()), [])

    def test_success_extracts_two_colocated_files_and_receipt(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.nupkg"
            make_archive(
                archive,
                [
                    ("runtimes/win-x86/native/conpty.dll", b"decoy-x86"),
                    (CONPTY_MEMBER, CONPTY_BYTES),
                    ("runtimes/win-x64/lib/uap10.0/conpty.lib", b"decoy-lib"),
                    (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES),
                    ("build/native/runtimes/x64/readme.txt", b"decoy-text"),
                ],
            )
            original_archive = archive.read_bytes()
            archive_sha256 = digest(original_archive)
            output = root / "runtime"
            with self.patch_pins(archive), redirect_stdout(io.StringIO()) as stdout:
                status = fetch.main([str(output), "--archive", str(archive)])
            self.assertEqual(status, 0)
            self.assertIn("ConPTY", stdout.getvalue())
            self.urlopen.assert_not_called()
            self.assertEqual(
                {p.name for p in output.iterdir()},
                {"conpty.dll", "OpenConsole.exe", fetch.RECEIPT_NAME},
            )
            self.assertTrue(all(p.is_file() for p in output.iterdir()))
            self.assertEqual((output / "conpty.dll").read_bytes(), CONPTY_BYTES)
            self.assertEqual((output / "OpenConsole.exe").read_bytes(), OPENCONSOLE_BYTES)
            receipt = json.loads((output / fetch.RECEIPT_NAME).read_text(encoding="utf-8"))
            self.assertEqual(receipt["package"], fetch.PACKAGE_ID)
            self.assertEqual(receipt["version"], fetch.PACKAGE_VERSION)
            self.assertEqual(receipt["archive_url"], fetch.ARCHIVE_URL)
            self.assertEqual(receipt["archive_sha256"], archive_sha256)
            self.assertEqual(set(receipt["files"]), {"conpty.dll", "OpenConsole.exe"})
            self.assertEqual(
                receipt["files"]["conpty.dll"],
                {"archive_path": CONPTY_MEMBER, "size": len(CONPTY_BYTES), "sha256": digest(CONPTY_BYTES)},
            )
            self.assertEqual(
                receipt["files"]["OpenConsole.exe"],
                {"archive_path": OPENCONSOLE_MEMBER, "size": len(OPENCONSOLE_BYTES), "sha256": digest(OPENCONSOLE_BYTES)},
            )
            self.assertEqual(archive.read_bytes(), original_archive)
            self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg", "runtime"})

    def test_default_download_uses_official_url_and_leaves_no_archive_in_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            fixture = root / "fixture.nupkg"
            make_archive(
                fixture,
                [(CONPTY_MEMBER, CONPTY_BYTES), (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES)],
            )
            payload = fixture.read_bytes()
            fixture.unlink()
            output = root / "runtime"
            captured = {}

            class Response:
                def __init__(self, data: bytes):
                    self._stream = io.BytesIO(data)
                    self.headers = {"Content-Length": str(len(data))}

                def __enter__(self):
                    return self

                def __exit__(self, *args):
                    return False

                def read(self, size: int = -1) -> bytes:
                    return self._stream.read(size)

            def fake_urlopen(request, timeout=None):
                captured["url"] = request.full_url
                captured["timeout"] = timeout
                return Response(payload)

            with (
                mock.patch.object(fetch.urllib.request, "urlopen", side_effect=fake_urlopen),
                mock.patch.multiple(
                    fetch,
                    PACKAGE_SHA256=digest(payload),
                    TARGETS=self.fixture_targets(),
                ),
                redirect_stdout(io.StringIO()),
            ):
                status = fetch.main([str(output)])
            self.assertEqual(status, 0)
            self.assertEqual(captured["url"], fetch.ARCHIVE_URL)
            self.assertEqual(captured["timeout"], fetch.DOWNLOAD_TIMEOUT_SECONDS)
            self.assertEqual(
                {p.name for p in output.iterdir()},
                {"conpty.dll", "OpenConsole.exe", fetch.RECEIPT_NAME},
            )
            self.assertEqual({p.name for p in root.iterdir()}, {"runtime"})

    def test_full_archive_hash_is_rejected_before_zip_open(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.nupkg"
            make_archive(
                archive,
                [(CONPTY_MEMBER, CONPTY_BYTES), (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES)],
            )
            original_archive = archive.read_bytes()
            output = root / "runtime"
            zip_open = mock.Mock(side_effect=AssertionError("zip archive must not be opened"))
            with (
                self.patch_pins(archive, archive_digest="0" * 64),
                mock.patch.object(fetch.zipfile, "ZipFile", zip_open),
            ):
                with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                    fetch.main([str(output), "--archive", str(archive)])
            zip_open.assert_not_called()
            self.assertFalse(output.exists())
            self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg"})
            self.assertEqual(archive.read_bytes(), original_archive)

            process = subprocess.run(
                [sys.executable, "-E", str(HERE / "fetch_conpty.py"), str(output), "--archive", str(archive)],
                capture_output=True,
                timeout=20,
            )
            self.assertEqual(process.returncode, 1)
            self.assertIn(b"SHA-256 mismatch", process.stderr)
            self.assertFalse(output.exists())
            self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg"})

    def test_missing_member_is_rejected_without_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.nupkg"
            make_archive(
                archive,
                [(CONPTY_MEMBER, CONPTY_BYTES), ("build/native/runtimes/x64/readme.txt", b"decoy")],
            )
            output = root / "runtime"
            with self.patch_pins(archive):
                with self.assertRaisesRegex(ValueError, "missing required member"):
                    fetch.main([str(output), "--archive", str(archive)])
            self.assertFalse(output.exists())
            self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg"})

    def test_duplicate_member_is_rejected_without_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.nupkg"
            make_archive(
                archive,
                [
                    (CONPTY_MEMBER, CONPTY_BYTES),
                    (CONPTY_MEMBER, CONPTY_BYTES),
                    (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES),
                ],
            )
            output = root / "runtime"
            with self.patch_pins(archive):
                with self.assertRaisesRegex(ValueError, "Duplicate archive member"):
                    fetch.main([str(output), "--archive", str(archive)])
            self.assertFalse(output.exists())
            self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg"})

    def test_member_hash_mismatch_is_rejected_without_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.nupkg"
            tampered = bytes([CONPTY_BYTES[0] ^ 0xFF]) + CONPTY_BYTES[1:]
            self.assertEqual(len(tampered), len(CONPTY_BYTES))
            make_archive(
                archive,
                [(CONPTY_MEMBER, tampered), (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES)],
            )
            output = root / "runtime"
            with self.patch_pins(archive):
                with self.assertRaisesRegex(ValueError, "member SHA-256 mismatch"):
                    fetch.main([str(output), "--archive", str(archive)])
            self.assertFalse(output.exists())
            self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg"})

    def test_member_size_mismatch_is_rejected_without_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.nupkg"
            make_archive(
                archive,
                [(CONPTY_MEMBER, CONPTY_BYTES), (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES + b"x")],
            )
            output = root / "runtime"
            with self.patch_pins(archive):
                with self.assertRaisesRegex(ValueError, "member size mismatch"):
                    fetch.main([str(output), "--archive", str(archive)])
            self.assertFalse(output.exists())
            self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg"})

    def test_symlink_member_is_rejected_without_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.nupkg"
            link_target = b"../../outside"
            link = zipfile.ZipInfo(CONPTY_MEMBER)
            link.create_system = 3
            link.external_attr = (stat.S_IFLNK | 0o777) << 16
            make_archive(
                archive,
                [(link, link_target), (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES)],
            )
            output = root / "runtime"
            with self.patch_pins(archive, targets=self.fixture_targets(conpty=link_target)):
                with self.assertRaisesRegex(ValueError, "Symlink archive member"):
                    fetch.main([str(output), "--archive", str(archive)])
            self.assertFalse(output.exists())
            self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg"})

    def test_existing_output_directory_or_file_is_preserved(self):
        for kind in ("directory", "file"):
            with self.subTest(kind=kind), tempfile.TemporaryDirectory() as temporary:
                root = Path(temporary)
                archive = root / "fixture.nupkg"
                make_archive(
                    archive,
                    [(CONPTY_MEMBER, CONPTY_BYTES), (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES)],
                )
                output = root / "runtime"
                if kind == "directory":
                    output.mkdir()
                    (output / "keep.txt").write_text("original", encoding="utf-8")
                    (output / "nested").mkdir()
                    (output / "nested" / "keep.txt").write_text("nested", encoding="utf-8")
                    before = {
                        p.relative_to(output).as_posix(): p.read_bytes()
                        for p in output.rglob("*")
                        if p.is_file()
                    }
                else:
                    output.write_text("existing file", encoding="utf-8")
                    before = {}
                with self.patch_pins(archive):
                    with self.assertRaises(FileExistsError):
                        fetch.main([str(output), "--archive", str(archive)])
                if kind == "directory":
                    after = {
                        p.relative_to(output).as_posix(): p.read_bytes()
                        for p in output.rglob("*")
                        if p.is_file()
                    }
                    self.assertEqual(after, before)
                    self.assertEqual({p.name for p in output.iterdir()}, {"keep.txt", "nested"})
                else:
                    self.assertEqual(output.read_text(encoding="utf-8"), "existing file")
                self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg", "runtime"})

    def test_failure_removes_only_own_partial_output(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.nupkg"
            tampered = bytes([CONPTY_BYTES[0] ^ 0xFF]) + CONPTY_BYTES[1:]
            make_archive(
                archive,
                [(CONPTY_MEMBER, tampered), (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES)],
            )
            sibling = root / "sibling"
            sibling.mkdir()
            (sibling / "keep.txt").write_text("keep", encoding="utf-8")
            lookalike = root / ".conpty-user"
            lookalike.mkdir()
            (lookalike / "keep.txt").write_text("keep", encoding="utf-8")
            output = root / "runtime"
            with self.patch_pins(archive):
                with self.assertRaisesRegex(ValueError, "member SHA-256 mismatch"):
                    fetch.main([str(output), "--archive", str(archive)])
            self.assertFalse(output.exists())
            self.assertEqual(
                {p.name for p in root.iterdir()},
                {"fixture.nupkg", "sibling", ".conpty-user"},
            )
            self.assertEqual((sibling / "keep.txt").read_text(encoding="utf-8"), "keep")
            self.assertEqual((lookalike / "keep.txt").read_text(encoding="utf-8"), "keep")

    def test_archive_and_member_size_limits_are_enforced(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.nupkg"
            make_archive(
                archive,
                [(CONPTY_MEMBER, CONPTY_BYTES), (OPENCONSOLE_MEMBER, OPENCONSOLE_BYTES)],
            )
            output = root / "runtime"
            zip_open = mock.Mock(side_effect=AssertionError("zip archive must not be opened"))
            with (
                mock.patch.multiple(
                    fetch,
                    MAX_ARCHIVE_BYTES=archive.stat().st_size - 1,
                    PACKAGE_SHA256=digest(archive.read_bytes()),
                    TARGETS=self.fixture_targets(),
                ),
                mock.patch.object(fetch.zipfile, "ZipFile", zip_open),
            ):
                with self.assertRaisesRegex(ValueError, "size limit"):
                    fetch.main([str(output), "--archive", str(archive)])
            zip_open.assert_not_called()
            self.assertFalse(output.exists())

            with (
                self.patch_pins(archive),
                mock.patch.object(fetch, "MAX_MEMBER_BYTES", len(CONPTY_BYTES) - 1),
            ):
                with self.assertRaisesRegex(ValueError, "exceeds limit"):
                    fetch.main([str(output), "--archive", str(archive)])
            self.assertFalse(output.exists())

            with (
                self.patch_pins(archive),
                mock.patch.object(fetch, "MAX_EXTRACTED_BYTES", len(CONPTY_BYTES)),
            ):
                with self.assertRaisesRegex(ValueError, "Extracted size exceeds limit"):
                    fetch.main([str(output), "--archive", str(archive)])
            self.assertFalse(output.exists())
            self.assertEqual({p.name for p in root.iterdir()}, {"fixture.nupkg"})


if __name__ == "__main__":
    unittest.main()
