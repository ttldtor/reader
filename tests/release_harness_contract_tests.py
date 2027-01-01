# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Exercise the actual release harness admission block in disposable offline Git repositories.
Run: python tests/release_harness_contract_tests.py. Requires Git and Bash (Git for Windows
on Windows), no network, C++ build, user state or publication. Temporary repositories are
removed automatically. Exit 0: pass/help; 1: failure. unittest --help runs no tests.
"""
from pathlib import Path
import os
import json
import sys
import hashlib
import shutil
import subprocess
import tempfile
import textwrap
import unittest

WORKFLOW = Path(__file__).resolve().parents[1] / '.github/workflows/release.yml'
OVERLAY = ('.github/workflows/release.yml', 'tests/comic_smoke.py',
           'tests/comic_palette_contract_tests.py', 'tests/settings_smoke_contract_tests.py',
           'tests/release_harness_contract_tests.py', 'tests/portals_host_tests.cpp',
           'tests/library_tests.cpp', 'tests/library_service_tests.cpp', 'tests/position_tests.cpp',
           'tools/release/package.py', 'tools/ci/test_release_helpers.py')


class HarnessAdmissionTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='reader-harness-contract-')
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.env = os.environ.copy()
        # These repositories are offline fixtures; never inherit real remote configuration.
        self.env['GIT_CONFIG_COUNT'] = '0'
        self.git('init', '-b', 'main')
        self.git('config', 'user.name', 'Fixture')
        self.git('config', 'user.email', 'fixture@example.invalid')
        for name in OVERLAY:
            file = self.root / name
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text('base\n')
        self.git('add', '.')
        self.git('commit', '-m', 'Fixture base')
        self.source = self.git('rev-parse', 'HEAD').strip()

    def git(self, *args):
        return subprocess.check_output(['git', *args], cwd=self.root, env=self.env,
                                       text=True, stderr=subprocess.PIPE)

    def admit(self, changed=None, main_at_source=False, fail_diff=False):
        if changed:
            file = self.root / changed
            file.parent.mkdir(parents=True, exist_ok=True)
            file.write_text('changed\n')
            self.git('add', '--', changed)
            self.git('commit', '-m', 'Fixture continuation')
        harness = self.git('rev-parse', 'HEAD').strip()
        self.git('update-ref', 'refs/remotes/origin/main', self.source if main_at_source else harness)
        workflow = WORKFLOW.read_text(encoding='utf-8')
        block = workflow.split('          # BEGIN release harness admission\n', 1)[1]
        block = block.split('          # END release harness admission', 1)[0]
        script = self.root / 'admission.sh'
        body = textwrap.dedent(block)
        if fail_diff:
            body = 'git() { if [[ \"$1\" == diff ]]; then return 42; fi; command git \"$@\"; }\n' + body
        script.write_text(body, encoding='utf-8', newline='\n')
        bash = str(Path(os.environ.get('ProgramFiles', 'C:/Program Files')) / 'Git/bin/bash.exe') if os.name == 'nt' else shutil.which('bash')
        self.assertTrue(bash and Path(bash).is_file(), 'Bash is required for policy contracts')
        env = self.env | {'RELEASE_SOURCE': self.source, 'RELEASE_HARNESS': harness,
                          'GITHUB_OUTPUT': (self.root / 'outputs.txt').as_posix()}
        return subprocess.run([bash, script.as_posix()], cwd=self.root, env=env,
                              text=True, capture_output=True, timeout=30)

    def test_identical_tag_and_harness_are_admitted(self):
        result = self.admit()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn('harness=' + self.source, (self.root / 'outputs.txt').read_text())

    def test_comic_harness_correction_is_admitted(self):
        result = self.admit('tests/comic_smoke.py')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_settings_fixture_correction_is_admitted(self):
        result = self.admit('tests/settings_smoke_contract_tests.py')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_host_fixture_correction_is_admitted(self):
        result = self.admit('tests/portals_host_tests.cpp')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_canonical_registered_path_fixtures_are_admitted(self):
        for path in ('tests/library_tests.cpp', 'tests/library_service_tests.cpp', 'tests/position_tests.cpp'):
            with self.subTest(path=path):
                result = self.admit(path)
                self.assertEqual(result.returncode, 0, result.stderr)

    def test_product_ui_change_is_rejected(self):
        result = self.admit('src/ui/app.cpp')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Not a harness-only change', result.stderr)

    def test_product_build_change_is_rejected(self):
        result = self.admit('CMakeLists.txt')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Not a harness-only change', result.stderr)

    def test_packaging_tooling_correction_is_admitted(self):
        result = self.admit('tools/release/package.py')
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_sdk_pin_change_is_rejected(self):
        result = self.admit('tools/ci/fetch_portals.py')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Not a harness-only change', result.stderr)

    def test_unmerged_harness_is_rejected(self):
        result = self.admit('tests/comic_smoke.py', main_at_source=True)
        self.assertNotEqual(result.returncode, 0)

    def test_diff_failure_is_not_treated_as_an_empty_allowlisted_diff(self):
        result = self.admit(fail_diff=True)
        self.assertEqual(result.returncode, 42, result.stderr)
        self.assertFalse((self.root / 'outputs.txt').exists())

    def test_chemistry_smoke_is_a_release_gate_with_retained_evidence(self):
        workflow = WORKFLOW.read_text(encoding='utf-8')
        graphics = workflow.split('name: Native Markdown graphics smoke', 1)[1].split('      - name:', 1)[0]
        self.assertIn("steps.build_test.outcome == 'success' && steps.ui.outcome == 'success'", graphics)
        self.assertIn('python tests/chemistry_smoke.py --exe "$env:RUNNER_TEMP/reader-build/$exe"', graphics)
        self.assertIn('--evidence-dir "$env:RUNNER_TEMP/chemistry-smoke" @terminalArgs', graphics)
        self.assertIn('if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }', graphics.split('python tests/chemistry_smoke.py', 1)[1])
        self.assertIn('${{ runner.temp }}/chemistry-smoke', workflow)
        self.assertIn('python tests/phenol_smoke.py --exe "$env:RUNNER_TEMP/reader-build/$exe"', graphics)
        self.assertIn('--evidence-dir "$env:RUNNER_TEMP/phenol-smoke" @terminalArgs', graphics)
        self.assertIn('if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }', graphics.split('python tests/phenol_smoke.py', 1)[1])
        self.assertIn('${{ runner.temp }}/phenol-smoke', workflow)
        self.assertIn('python tests/polyhydroxy_smoke.py --exe "$env:RUNNER_TEMP/reader-build/$exe"', graphics)
        self.assertIn('--evidence-dir "$env:RUNNER_TEMP/polyhydroxy-smoke" @terminalArgs', graphics)
        self.assertIn('if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }', graphics.split('python tests/polyhydroxy_smoke.py', 1)[1])
        self.assertIn('${{ runner.temp }}/polyhydroxy-smoke', workflow)
        self.assertIn("native_graphics = '${{ steps.graphics.outcome }}'", workflow)

    def test_packages_are_retained_before_ui_but_draft_waits_for_all_gates(self):
        workflow = WORKFLOW.read_text(encoding='utf-8')
        self.assertLess(workflow.index('name: Full CTest'), workflow.index('name: Preserve raw inputs after build'))
        self.assertLess(workflow.index('name: Retain raw build and packaging inputs'), workflow.index('name: Package Release'))
        self.assertLess(workflow.index('name: reader-${{ matrix.sdk }}'), workflow.index('name: UI and paged-reader smoke'))
        self.assertIn('needs: [validate, native]', workflow)
        self.assertIn('provenance:\n    needs: [validate, native, terminal-pixels]', workflow)
        self.assertIn('draft:\n    needs: [validate, native, terminal-pixels, provenance]', workflow)
        for name in ('Package Release', 'UI and paged-reader smoke', 'Native Markdown graphics smoke'):
            block = workflow.split('name: ' + name, 1)[1].split('      - ', 1)[0]
            self.assertIn("steps.build_test.outcome == 'success'", block)
        self.assertIn("if: always() && steps.build.outcome == 'success'", workflow)


class RawSnapshotTests(unittest.TestCase):
    def snapshot(self, result='success', config='Release', build='success', with_log=True):
        temporary = tempfile.TemporaryDirectory(prefix='reader-snapshot-contract-')
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        files = {'reader-build/reader.exe': b'qualified executable', 'reader-build/pdfium.dll': b'runtime',
                 'reader-build/CMakeCache.txt': b'original cache',
                 'reader-build/Testing/Temporary/LastTest.log': b'CTest passed',
                 'reader-build/licenses/pdfium-8244/NOTICE': b'notice',
                 'reader-build/_deps/probe-src/LICENSE': b'license',
                 'reader-build/_deps/probe-src/.git/config': b'must not copy',
                 'reader-build/CMakeFiles/unused.obj': b'must not copy',
                 'portals/include/.notice': b'public hidden SDK notice',
                 'tools/release/package.py': b"EXTERNAL_NOTICES = {'probe': {'LICENSE': ('target', 'hash')}}"}
        for name, data in files.items():
            target = root / name; target.parent.mkdir(parents=True, exist_ok=True); target.write_bytes(data)
        (root / 'portals/reader-portals-receipt.json').write_text(json.dumps({'files': {'include/.notice': hashlib.sha256(files['portals/include/.notice']).hexdigest()}}))
        if not with_log:
            (root / 'reader-build/Testing/Temporary/LastTest.log').unlink()
        workflow = WORKFLOW.read_text(encoding='utf-8')
        block = workflow.split('          # BEGIN raw qualification snapshot\n', 1)[1]
        block = block.split('          # END raw qualification snapshot', 1)[0]
        env = os.environ | {'RUNNER_TEMP': str(root), 'CTEST_RESULT': result, 'BUILD_RESULT': build, 'SNAPSHOT_PLATFORM': 'windows',
                            'SNAPSHOT_CONFIG': config, 'RELEASE_SOURCE': 'a' * 40, 'RELEASE_HARNESS': 'b' * 40}
        child = subprocess.run([sys.executable, '-c', textwrap.dedent(block)], cwd=root, env=env, capture_output=True, text=True)
        return root, child

    def test_release_preserves_exact_hidden_sdk_and_minimal_packager_inputs(self):
        root, result = self.snapshot()
        self.assertEqual(result.returncode, 0, result.stderr)
        snapshot = root / 'retained-inputs'
        identity = json.loads((snapshot / 'identity.json').read_text())
        actual = {path.relative_to(snapshot).as_posix() for path in snapshot.rglob('*') if path.is_file()} - {'identity.json'}
        self.assertEqual(actual, set(identity['files']))
        self.assertIn('sdk/include/.notice', actual)
        self.assertIn('build/_deps/probe-src/LICENSE', actual)
        self.assertFalse(any('.git' in name or name.endswith('.obj') for name in actual))
        for name, digest in identity['files'].items():
            self.assertEqual(hashlib.sha256((snapshot / name).read_bytes()).hexdigest(), digest)
        workflow = WORKFLOW.read_text(encoding='utf-8')
        raw_upload = workflow.split('name: Retain raw build and packaging inputs', 1)[1].split('name: Package Release', 1)[0]
        self.assertIn('include-hidden-files: true', raw_upload)

    def test_failed_ctest_retains_inputs_without_claiming_qualification(self):
        root, result = self.snapshot(result='failure')
        self.assertEqual(result.returncode, 0, result.stderr)
        identity = json.loads((root / 'retained-inputs/identity.json').read_text())
        self.assertEqual(identity['build'], 'success')
        self.assertEqual(identity['ctest'], 'failure')
        self.assertIn('build/reader.exe', identity['files'])

    def test_missing_ctest_log_preserves_binary_and_marks_missing_proof(self):
        root, result = self.snapshot(result='failure', with_log=False)
        self.assertEqual(result.returncode, 0, result.stderr)
        identity = json.loads((root / 'retained-inputs/identity.json').read_text())
        self.assertFalse(identity['ctest_log_present'])
        self.assertEqual(identity['ctest'], 'failure')
        self.assertIn('build/reader.exe', identity['files'])

    def test_failed_build_cannot_create_inputs(self):
        root, result = self.snapshot(result='skipped', build='failure')
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse((root / 'retained-inputs').exists())

    def test_debug_retains_binary_and_original_cache_without_sdk_copies(self):
        root, result = self.snapshot(config='Debug')
        self.assertEqual(result.returncode, 0, result.stderr)
        identity = json.loads((root / 'retained-inputs/identity.json').read_text())
        self.assertIn('build/reader.exe', identity['files'])
        self.assertIn('build/CMakeCache.txt', identity['files'])
        self.assertFalse(any(name.startswith('sdk/') or '/_deps/' in name for name in identity['files']))


class Debug061PolicyTests(unittest.TestCase):
    def setUp(self):
        import importlib.util
        path = WORKFLOW.parents[2] / 'tools/ci/recovery_061.py'
        spec = importlib.util.spec_from_file_location('recovery_policy', path)
        self.policy = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.policy)
        p = self.policy
        self.run = {'id': p.PRODUCER_RUN, 'run_attempt': 1, 'head_sha': p.PRODUCER_HARNESS,
                    'repository': {'full_name': 'ttldtor/reader'}, 'event': 'workflow_dispatch',
                    'path': '.github/workflows/release.yml', 'status': 'completed', 'conclusion': 'failure'}
        self.jobs = [{'name': n, 'status': 'completed', 'conclusion': 'success'} for n in (*p.REQUIRED_PROFILES, 'validate')]
        self.jobs += [{'name': 'draft', 'status': 'completed', 'conclusion': 'skipped'},
                      {'name': p.DEBUG_PROFILE, 'status': 'completed', 'conclusion': 'failure',
                       'steps': [{'name': 'Build and full CTest', 'conclusion': 'failure'}]}]
        self.identity = {'source_commit': p.SOURCE_COMMIT, 'harness_commit': p.PRODUCER_HARNESS,
                         'overlay_blobs': dict(p.PRODUCER_BLOBS)}
        self.log = ''
        for i in range(1, 81):
            name = p.FAILED_TEST if i == 51 else f'reader.case{i}'
            output = 'Library worker exceeded the test deadline' if i == 51 else 'body'
            outcome = 'Failed' if i == 51 else 'Passed'
            self.log += f'{i}/80 Test: {name}\nOutput:\n{output}\n<end of output>\nTest {outcome}.\n'

    def validate(self):
        return self.policy.validate_producer(self.run, self.jobs, self.identity, self.log)

    def test_exact_failed_producer_preserves_three_successful_profiles(self):
        result = self.validate()
        self.assertEqual((result['prior_tests'], result['prior_passed']), (80, 79))
        self.assertEqual(len(result['expected_test_names']), 80)

    def test_wrong_producer_attempt_or_repository_is_rejected(self):
        for key, value in [('run_attempt', 2), ('id', 1), ('head_sha', 'a'*40), ('conclusion', 'success')]:
            original = self.run[key]
            self.run[key] = value
            with self.assertRaises(ValueError): self.validate()
            self.run[key] = original
        self.run['repository']['full_name'] = 'other/repo'
        with self.assertRaises(ValueError): self.validate()

    def test_other_profile_failure_or_missing_profile_is_rejected(self):
        self.jobs[0]['conclusion'] = 'failure'
        with self.assertRaises(ValueError): self.validate()
        self.jobs[0]['conclusion'] = 'success'
        self.jobs.pop(0)
        with self.assertRaises(ValueError): self.validate()

    def test_retained_source_and_overlay_must_match(self):
        self.identity['source_commit'] = 'a'*40
        with self.assertRaises(ValueError): self.validate()
        self.identity['source_commit'] = self.policy.SOURCE_COMMIT
        self.identity['overlay_blobs']['tools/release/package.py'] = 'b'*40
        with self.assertRaises(ValueError): self.validate()

    def test_incomplete_or_different_failure_log_is_rejected(self):
        original = self.log
        self.log = original.replace('80/80 Test:', '79/80 Test:')
        with self.assertRaises(ValueError): self.validate()
        self.log = original.replace('Library worker exceeded the test deadline', 'assertion changed')
        with self.assertRaises(ValueError): self.validate()
        self.log = original.replace('reader.library_service', 'reader.some_other_test')
        with self.assertRaises(ValueError): self.validate()
        self.log = original.replace('Test Failed.', 'Test Passed.')
        with self.assertRaises(ValueError): self.validate()

    def test_product_build_and_pin_changes_are_rejected(self):
        allowed = sorted(self.policy.ALLOWED_HARNESS_PATHS)
        self.policy.validate_harness_paths(allowed)
        for path in ('CMakeLists.txt', 'src/library.cpp', 'tools/ci/fetch_portals.py'):
            with self.assertRaises(ValueError): self.policy.validate_harness_paths(allowed+[path])

    def test_ordinary_release_uses_same_windows_debug_isolation(self):
        workflow = WORKFLOW.read_text()
        self.assertIn("$testParallel = if ($IsWindows -and '${{ matrix.config }}' -eq 'Debug') { 1 } else { 2 }", workflow)
        self.assertIn('--parallel $testParallel', workflow)
        self.assertIn('cmake --build "$env:RUNNER_TEMP/reader-build" --parallel 2', workflow)

    def test_workflow_has_only_debug_and_retains_before_serial_ctest(self):
        workflow = (WORKFLOW.parent / 'release-061-debug-recovery.yml').read_text()
        self.assertIn('-DCMAKE_BUILD_TYPE=Debug', workflow)
        self.assertIn('-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDebug', workflow)
        self.assertIn('--parallel 1 --output-junit', workflow)
        self.assertLess(workflow.index('name: Retain Debug inputs'), workflow.index('name: Full serial CTest'))
        self.assertNotIn('Package Release', workflow)
        self.assertNotIn('gh release', workflow)
        for flag in ('MATH', 'DIAGRAMS', 'PLOTS'): self.assertIn(f'READER_ENABLE_NATIVE_{flag}=ON', workflow)


if __name__ == '__main__':
    unittest.main()
