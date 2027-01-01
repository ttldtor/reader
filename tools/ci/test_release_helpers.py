"""Focused tests for Reader CI archive and documentation helpers.

Usage: python tools/ci/test_release_helpers.py
Uses synthetic fixtures in OS-managed temporary directories; no network,
product build, user state or release publication. Exit 0 on success, 1 on test
failure. The helper also verifies help exits without required working inputs.
"""
import importlib.util
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("reader_fetch_portals", HERE / "fetch_portals.py")
fetch = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fetch)
package_spec = importlib.util.spec_from_file_location("reader_package", HERE.parent / "release/package.py")
package = importlib.util.module_from_spec(package_spec)
package_spec.loader.exec_module(package)
selector_spec = importlib.util.spec_from_file_location("reader_selector", HERE / "select_checks.py")
selector = importlib.util.module_from_spec(selector_spec)
selector_spec.loader.exec_module(selector)


def write_hyphenation_fixture(sdk):
    """Populate the SDK data inventory with distinct synthetic notice bytes."""
    base = sdk / "share/Portals/hyphenation"
    for name in package.HYPHENATION_NOTICES:
        path = base / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(("synthetic hyphenation " + name).encode())


class ReleaseHelperTests(unittest.TestCase):
    def test_change_scope_uses_focused_tests_only_for_known_keymap_inputs(self):
        self.assertEqual(selector.select(["README.md", "docs/usage.md"]), "none")
        self.assertEqual(selector.select(["src/keymap.cpp", "tests/keymap_tests.cpp"]), "keymap")
        self.assertEqual(selector.select(["src/ui/app.cpp", "tests/keymap_tests.cpp"]), "full")
        self.assertEqual(selector.select(["src/render/page_view.cpp"]), "full")
        self.assertEqual(selector.select(["src/ui/app.cpp", "src/formats/fb2.cpp"]), "full")
        self.assertEqual(selector.select(["src/ui/app.cpp", "CMakeLists.txt"]), "full")
        self.assertEqual(selector.select([".github/workflows/ci.yml"]), "full")
        self.assertEqual(selector.select(sorted(selector.HARNESS_FILES)), "none")
        self.assertEqual(selector.select(sorted(selector.HARNESS_FILES | {"src/ui/app.cpp"})), "full")
        self.assertEqual(selector.select(sorted(selector.HARNESS_FILES | {"CMakeLists.txt"})), "full")
        self.assertEqual(selector.select(sorted(selector.HARNESS_FILES | {".github/workflows/ci.yml"})), "full")
        self.assertEqual(selector.select(["tests/unknown.cpp"]), "full")

    def test_select_rejects_escape_and_skips_unrelated_files(self):
        self.assertEqual(fetch.select("root/install/lib/core.lib", "root/install"), Path("lib/core.lib"))
        self.assertIsNone(fetch.select("root/docs/index.html", "root/install"))
        for name in ("../escape", "/absolute", "root/install/../../escape", "root\\install\\escape", "root/install/C:escape"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                fetch.select(name, "root/install")

    def test_extract_keeps_install_only_and_rejects_symlink(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "fixture.zip"
            prefix = fetch.ASSETS["windows"][2]
            with zipfile.ZipFile(archive, "w") as z:
                z.writestr(prefix + "/lib/cmake/Portals/PortalsConfig.cmake", "fixture")
                z.writestr("portals-mvp-windows-x64-release/docs/ignored.html", "fixture")
            target = root / "output"
            target.mkdir()
            fetch.extract(archive, "windows", target)
            self.assertTrue((target / "lib/cmake/Portals/PortalsConfig.cmake").is_file())
            self.assertFalse((target / "docs").exists())
            bad = root / "bad.zip"
            with zipfile.ZipFile(bad, "w") as z:
                link = zipfile.ZipInfo(prefix + "/link")
                link.create_system = 3
                link.external_attr = 0o120777 << 16
                z.writestr(link, "elsewhere")
            target2 = root / "output2"
            target2.mkdir()
            with self.assertRaises(ValueError):
                fetch.extract(bad, "windows", target2)

    def test_settings_smoke_contract_fixtures(self):
        script = HERE.parents[1] / 'tests/settings_smoke_contract_tests.py'
        result = subprocess.run([sys.executable, str(script)], capture_output=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr.decode(errors='replace'))

    def test_debug_recovery_workflow_has_scoped_gates_and_valid_powershell(self):
        import base64
        import re
        path = HERE.parents[1] / '.github/workflows/debug-recovery.yml'
        text = path.read_text(encoding='utf-8-sig')
        for required in ('0b858d733ad154ffd6f675938b6fe1b2eb9bcb0f',
                         '26ed77c4c57f6288bd3d4591750759af678369f8',
                         'git merge-base --is-ancestor $source $harness',
                         'tests/settings_smoke_contract_tests.py',
                         'ctest --test-dir', "@('settings', 'keymaps', 'ux')",
                         "@('pdf', 'djvu', 'comic')", 'tests/two_page_smoke.py',
                         'if: always()', 'reader-debug-recovery'):
            self.assertIn(required, text)
        self.assertNotIn('gh release', text)
        blocks = re.findall(r'(?m)^        run: \|\n((?: {10}.*\n|\n)*)', text)
        self.assertGreaterEqual(len(blocks), 4)
        for block in blocks:
            script = '\n'.join(line[10:] for line in block.splitlines())
            encoded = base64.b64encode(script.encode('utf-8')).decode('ascii')
            parser = ("$s=[Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('" + encoded + "')); "
                      "$t=$null; $e=$null; [void][System.Management.Automation.Language.Parser]::ParseInput($s,[ref]$t,[ref]$e); "
                      "if ($e.Count) { exit 1 }")
            result = subprocess.run(['pwsh', '-NoProfile', '-Command', parser], capture_output=True, timeout=10)
            self.assertEqual(result.returncode, 0, result.stderr.decode(errors='replace'))

    def test_build_cache_rejects_wrong_configuration_source_and_provider(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            build = root / "build"
            source = root / "source"
            build.mkdir()
            source.mkdir()
            cache = build / "CMakeCache.txt"
            def set_cache(config, home, provider):
                cache.write_text(f"CMAKE_BUILD_TYPE:STRING={config}\nCMAKE_HOME_DIRECTORY:INTERNAL={home.as_posix()}\nREADER_PORTALS_PROVIDER:STRING={provider}\n")
            set_cache("Release", source, "PACKAGE")
            self.assertEqual(package.read_build_cache(build, source)["READER_PORTALS_PROVIDER"], "PACKAGE")
            for config, home, provider in [("Debug", source, "PACKAGE"), ("Release", root, "PACKAGE"), ("Release", source, "SOURCE")]:
                set_cache(config, home, provider)
                with self.assertRaises(ValueError):
                    package.read_build_cache(build, source)

    def test_archive_notice_manifest_rejects_missing_or_changed_notice(self):
        import hashlib
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "fixture.zip"
            expected = {"licenses/a.txt": hashlib.sha256(b"notice").hexdigest()}
            with zipfile.ZipFile(path, "w") as z:
                z.writestr("release/licenses/a.txt", b"notice")
            package.verify_archive(path, "release", expected)
            with self.assertRaises(ValueError):
                package.verify_archive(path, "release", {"licenses/missing.txt": "0" * 64})
            with self.assertRaises(ValueError):
                package.verify_archive(path, "release", {"licenses/a.txt": "0" * 64})

    def test_new_sdk_syntax_notices_are_packaged_and_required(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            sdk = root / "sdk"
            write_hyphenation_fixture(sdk)
            licenses = sdk / "share/Portals/licenses"
            licenses.mkdir(parents=True)
            names = ("code-language-data-LICENSE.txt", "lexilla-runtime-LICENSE.txt",
                     "lexilla-style-data-LICENSE.txt", "scintilla-runtime-LICENSE.txt")
            for name in package.SDK_NOTICES:
                (licenses / name).write_bytes(("SDK notice " + name).encode())
            pdfium = root / "licenses/pdfium-8244"
            pdfium.mkdir(parents=True)
            (pdfium / "manifest.json").write_text("{}")
            stage = root / "stage"
            stage.mkdir()
            with patch.object(package, "ROOT", root), patch.object(package, "PROJECT_NOTICES", ()), \
                 patch.object(package, "EXTERNAL_NOTICES", {}):
                required = package.collect_notices(stage, sdk, {})
                for name in names:
                    target = package.SDK_NOTICES[name]
                    self.assertEqual((stage / target).read_bytes(), (licenses / name).read_bytes())
                    self.assertIn(target, required)
                (licenses / names[0]).unlink()
                with self.assertRaises(FileNotFoundError):
                    package.collect_notices(root / "missing", sdk, {})

    def test_hyphenation_files_are_mandatory_and_archive_bytes_verified(self):
        import hashlib
        from unittest.mock import patch
        expected_names = {"README.md", "LPPL-1.3c.txt", "upstream/hyph-ru.tex", "upstream/hyph-en-us.tex",
                          "generated/ru.inc", "generated/en_us.inc", "generated/manifest.json",
                          "tools/generate_hyphenation.py"}
        self.assertEqual(set(package.HYPHENATION_NOTICES), expected_names)
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            sdk = root / "sdk"
            write_hyphenation_fixture(sdk)
            pdfium = root / "licenses/pdfium-8244"
            pdfium.mkdir(parents=True)
            (pdfium / "manifest.json").write_text("{}")
            stage = root / "stage"
            with patch.object(package, "ROOT", root), patch.object(package, "PROJECT_NOTICES", ()), \
                 patch.object(package, "SDK_NOTICES", {}), patch.object(package, "EXTERNAL_NOTICES", {}):
                required = package.collect_notices(stage, sdk, {})
                for name in package.HYPHENATION_NOTICES:
                    target = "licenses/portals-hyphenation/" + name
                    original = (sdk / "share/Portals/hyphenation" / name).read_bytes()
                    self.assertEqual((stage / target).read_bytes(), original)
                    self.assertEqual(required[target], hashlib.sha256(original).hexdigest())
                for name in package.HYPHENATION_NOTICES:
                    source = sdk / "share/Portals/hyphenation" / name
                    original = source.read_bytes()
                    source.unlink()
                    with self.subTest(missing=name), self.assertRaises(FileNotFoundError):
                        package.collect_notices(root / "missing", sdk, {})
                    source.write_bytes(original)
                archive = root / "release.zip"
                with zipfile.ZipFile(archive, "w") as output:
                    for name in required:
                        output.writestr("release/" + name, (stage / name).read_bytes())
                package.verify_archive(archive, "release", required)
                for name in package.HYPHENATION_NOTICES:
                    target = "licenses/portals-hyphenation/" + name
                    for defect in ("missing", "changed"):
                        broken = root / (defect + ".zip")
                        with zipfile.ZipFile(broken, "w") as output:
                            for archived in required:
                                if archived == target and defect == "missing":
                                    continue
                                data = (stage / archived).read_bytes()
                                output.writestr("release/" + archived,
                                                b"changed" if archived == target else data)
                        with self.subTest(file=name, defect=defect), self.assertRaises(ValueError):
                            package.verify_archive(broken, "release", required)

    def test_cmake_bool_values_preserve_native_feature_admission(self):
        for value in ("ON", "TRUE", "YES", "Y", "1", "2", "true"):
            self.assertTrue(package.cmake_enabled(value), value)
        for value in ("", "0", "OFF", "NO", "FALSE", "N", "IGNORE", "NOTFOUND", "missing-NOTFOUND"):
            self.assertFalse(package.cmake_enabled(value), value)

    def test_chemistry_feature_is_recorded_and_triggers_drawing_notices(self):
        features = package.native_graphics_features({"READER_ENABLE_NATIVE_CHEMISTRY": "ON"})
        self.assertTrue(features["READER_ENABLE_NATIVE_CHEMISTRY"])
        self.assertTrue(any(features.values()))
        self.assertTrue(all(not value for key, value in features.items()
                            if key != "READER_ENABLE_NATIVE_CHEMISTRY"))
        self.assertFalse(any(package.native_graphics_features({}).values()))

    def test_optional_drawing_notices_are_required_only_when_enabled(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            sdk = root / "sdk"
            write_hyphenation_fixture(sdk)
            notices = sdk / "share/PortalsDrawing/licenses"
            notices.mkdir(parents=True)
            for name in package.DRAWING_NOTICES:
                (notices / name).write_text("drawing " + name)
            pdfium = root / "licenses/pdfium-8244"
            pdfium.mkdir(parents=True)
            (pdfium / "manifest.json").write_text("{}")
            with patch.object(package, "ROOT", root), patch.object(package, "PROJECT_NOTICES", ()), \
                 patch.object(package, "SDK_NOTICES", {}), patch.object(package, "EXTERNAL_NOTICES", {}):
                required = package.collect_notices(root / "enabled", sdk, {}, drawing=True)
                for name in package.DRAWING_NOTICES:
                    self.assertEqual((root / "enabled/licenses/portals-drawing" / name).read_text(), "drawing " + name)
                    self.assertIn("licenses/portals-drawing/" + name, required)
                (notices / "OFL.txt").unlink()
                with self.assertRaises(FileNotFoundError):
                    package.collect_notices(root / "missing", sdk, {}, drawing=True)
                required = package.collect_notices(root / "disabled", sdk, {})
                self.assertFalse(any("portals-drawing" in name for name in required))

    def test_sdk_receipt_rejects_changed_sdk_and_wrong_cache(self):
        import hashlib
        import json
        with tempfile.TemporaryDirectory() as temporary:
            sdk = Path(temporary) / "sdk"
            config = sdk / "lib/cmake/Portals/PortalsConfig.cmake"
            config.parent.mkdir(parents=True)
            config.write_text("verified")
            receipt = {"kind": "windows", "version": package.SDK_VERSION, "source_commit": package.SDK_COMMIT,
                       "archive_sha256": package.SDK_INFO["windows"],
                       "files": {"lib/cmake/Portals/PortalsConfig.cmake": package.digest(config)}}
            (sdk / "reader-portals-receipt.json").write_text(json.dumps(receipt))
            cache = {"Portals_DIR": str(config.parent)}
            package.verify_sdk(sdk, "windows", cache)
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "linux", cache)
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "windows", {"Portals_DIR": str(sdk)})
            drawing_cache = cache | {"READER_ENABLE_NATIVE_MATH": "TRUE"}
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "windows", drawing_cache)
            drawing_cache["PortalsDrawing_DIR"] = str(sdk / "lib/cmake/PortalsDrawing")
            package.verify_sdk(sdk, "windows", drawing_cache)
            chemistry_cache = cache | {"READER_ENABLE_NATIVE_CHEMISTRY": "ON"}
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "windows", chemistry_cache)
            chemistry_cache["PortalsDrawing_DIR"] = str(sdk / "lib/cmake/PortalsDrawing")
            package.verify_sdk(sdk, "windows", chemistry_cache)
            config.write_text("changed")
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "windows", cache)

    def test_sdk_accepts_only_verified_automatic_drawing_import(self):
        import json
        with tempfile.TemporaryDirectory() as temporary:
            sdk = Path(temporary) / "sdk"
            config = sdk / "lib/cmake/Portals/PortalsConfig.cmake"
            export = sdk / "lib/cmake/PortalsDrawing/PortalsDrawingTargets.cmake"
            provenance = sdk / "share/PortalsDrawing/licenses/provenance.json"
            for path in (config, export, provenance):
                path.parent.mkdir(parents=True, exist_ok=True)
            config.write_text('''include("${CMAKE_CURRENT_LIST_DIR}/PortalsTargets.cmake")
set(Portals_drawing_FOUND ON)
if(Portals_drawing_FOUND AND NOT TARGET portals::drawing)
  include("${CMAKE_CURRENT_LIST_DIR}/../PortalsDrawing/PortalsDrawingTargets.cmake")
endif()
''')
            export.write_text("# imported drawing targets")
            provenance.write_text("{}")
            def write_receipt(paths):
                files = {path.relative_to(sdk).as_posix(): package.digest(path) for path in paths}
                receipt = {"kind": "windows", "version": package.SDK_VERSION,
                           "source_commit": package.SDK_COMMIT, "archive_sha256": package.SDK_INFO["windows"],
                           "files": files}
                (sdk / "reader-portals-receipt.json").write_text(json.dumps(receipt))
            paths = (config, export, provenance)
            write_receipt(paths)
            cache = {"Portals_DIR": str(config.parent), "READER_ENABLE_NATIVE_DIAGRAMS": "ON"}
            package.verify_sdk(sdk, "windows", cache)
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "windows", cache | {"PortalsDrawing_DIR": str(sdk / "other")})
            original = config.read_text()
            config.write_text(original.replace('set(Portals_drawing_FOUND ON)', 'set(Portals_drawing_FOUND OFF)'))
            write_receipt(paths)
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "windows", cache)
            config.write_text(original.replace('include("${CMAKE_CURRENT_LIST_DIR}/../PortalsDrawing/PortalsDrawingTargets.cmake")', ''))
            write_receipt(paths)
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "windows", cache)
            config.write_text(original)
            export.unlink()
            write_receipt((config, provenance))
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "windows", cache)
            provenance.unlink()
            export.write_text("# imported drawing targets")
            write_receipt((config, export))
            with self.assertRaises(ValueError):
                package.verify_sdk(sdk, "windows", cache)

    def test_workflow_configure_passes_constructed_arguments_to_cmake(self):
        import json
        import re
        for name in ("ci.yml", "release.yml"):
            path = HERE.parents[1] / ".github/workflows" / name
            text = path.read_text(encoding="utf-8-sig")
            block = text.split("      - name: Configure\n", 1)[1].split("      - name:", 1)[0]
            commands = block.split("        run: |\n", 1)[1]
            commands = "\n".join(line[10:] for line in commands.splitlines())
            commands = commands.replace("${{ matrix.config }}", "Release")
            script = "function cmake { $script:actual = @($args); $global:LASTEXITCODE = 0 }\n" + commands + "\n$script:actual | ConvertTo-Json -Compress\n"
            process = subprocess.run(["pwsh", "-NoProfile", "-Command", script], capture_output=True, text=True, timeout=10)
            self.assertEqual(process.returncode, 0, process.stderr)
            args = json.loads(process.stdout)
            self.assertIn("-S", args)
            self.assertIn("-B", args)
            self.assertIn("-DCMAKE_BUILD_TYPE=Release", args)
            self.assertIn("-DREADER_ENABLE_NATIVE_MATH=ON", args)
            self.assertIn("-DREADER_ENABLE_NATIVE_DIAGRAMS=ON", args)
            self.assertIn("-DREADER_ENABLE_NATIVE_PLOTS=ON", args)
            self.assertIn("-DREADER_ENABLE_NATIVE_CHEMISTRY=ON", args)
            self.assertTrue(any(x.startswith("-DPortals_DIR=") for x in args))
            if sys.platform == "linux":
                self.assertIn("-DCMAKE_C_COMPILER=/usr/bin/gcc-14", args)
                self.assertIn("-DCMAKE_CXX_COMPILER=/usr/bin/g++-14", args)

    def test_help_requires_no_work_inputs(self):
        for script in (HERE / "fetch_portals.py", HERE / "check_docs.py", HERE / "select_checks.py", HERE.parent / "release/package.py"):
            with self.subTest(script=script):
                process = subprocess.run([sys.executable, "-E", str(script), "--help"], capture_output=True, timeout=10)
                self.assertEqual(process.returncode, 0, process.stderr.decode(errors="replace"))
                bootstrap = "import runpy,sys; sys.stdout.reconfigure(encoding='cp1252'); sys.argv=[sys.argv[1], '--help']; runpy.run_path(sys.argv[0], run_name='__main__')"
                restricted = subprocess.run([sys.executable, "-E", "-c", bootstrap, str(script)], capture_output=True, timeout=10)
                self.assertEqual(restricted.returncode, 0, restricted.stderr.decode(errors="replace"))
                self.assertIn(b"Usage:", restricted.stdout)

    def test_wrong_digest_does_not_create_destination(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            archive = root / "wrong.zip"
            archive.write_bytes(b"not a released SDK")
            destination = root / "out"
            process = subprocess.run([sys.executable, "-E", str(HERE / "fetch_portals.py"), "windows", str(destination), "--archive", str(archive)], capture_output=True, timeout=10)
            self.assertEqual(process.returncode, 1)
            self.assertFalse(destination.exists())


if __name__ == "__main__":
    unittest.main()
