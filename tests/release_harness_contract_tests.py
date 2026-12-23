# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Exercise the actual release harness admission block in disposable offline Git repositories.
Run: python tests/release_harness_contract_tests.py. Requires Git and Bash (Git for Windows
on Windows), no network, C++ build, user state or publication. Temporary repositories are
removed automatically. Exit 0: pass/help; 1: failure. unittest --help runs no tests.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import textwrap
import unittest

WORKFLOW = Path(__file__).resolve().parents[1] / '.github/workflows/release.yml'
OVERLAY = ('.github/workflows/release.yml', 'tests/comic_smoke.py',
           'tests/comic_palette_contract_tests.py', 'tests/release_harness_contract_tests.py')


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

    def test_product_build_change_is_rejected(self):
        result = self.admit('CMakeLists.txt')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('Not a harness-only change', result.stderr)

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

    def test_packages_are_retained_before_ui_but_draft_waits_for_all_gates(self):
        workflow = WORKFLOW.read_text(encoding='utf-8')
        self.assertLess(workflow.index('name: Build and full CTest'), workflow.index('name: Package Release'))
        self.assertLess(workflow.index('name: reader-${{ matrix.sdk }}'), workflow.index('name: UI and paged-reader smoke'))
        self.assertIn('needs: [validate, native]', workflow)


if __name__ == '__main__':
    unittest.main()
