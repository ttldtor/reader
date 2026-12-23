# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Offline negative tests for the fixed graphics continuation admission policy."""
import copy
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.ci import graphics_recovery_061 as policy


class AdmissionTests(unittest.TestCase):
    def setUp(self):
        self.run = {'id': policy.RUN, 'run_attempt': 1, 'repository': {'full_name': 'ttldtor/reader'},
                    'head_sha': policy.HARNESS, 'event': 'workflow_dispatch',
                    'path': '.github/workflows/release-061-debug-recovery.yml',
                    'status': 'completed', 'conclusion': 'failure'}
        names = ('Validate producer and harness', 'Apply and identify controlled harness', 'Configure',
                 'Build', 'Snapshot Debug inputs before CTest', 'Retain Debug inputs', 'Full serial CTest',
                 'UI and paged-reader smoke', 'Record gate outcomes', 'Preserve recovery evidence')
        steps = [{'name': n, 'conclusion': 'success'} for n in names]
        steps.append({'name': 'Native Markdown graphics smoke', 'conclusion': 'failure'})
        self.jobs = {'jobs': [{'name': 'recovery', 'status': 'completed', 'conclusion': 'failure', 'steps': steps}]}

    def test_expected_run_and_paths(self):
        policy.validate_run(self.run, self.jobs)
        policy.validate_paths(list(policy.ALLOWED))

    def test_rejects_other_attempt_repository_and_harness(self):
        for key, value in [('run_attempt', 2), ('head_sha', 'bad'), ('repository', {'full_name': 'other/repo'})]:
            with self.subTest(key=key), self.assertRaises(ValueError):
                run = copy.deepcopy(self.run)
                run[key] = value
                policy.validate_run(run, self.jobs)

    def test_rejects_other_failures_and_missing_gate(self):
        for mode in ('failure', 'missing', 'duplicate'):
            jobs = copy.deepcopy(self.jobs)
            steps = jobs['jobs'][0]['steps']
            if mode == 'failure':
                steps[0]['conclusion'] = 'failure'
            elif mode == 'missing':
                del steps[0]
            else:
                steps.append(copy.deepcopy(steps[0]))
            with self.subTest(mode=mode), self.assertRaises(ValueError):
                policy.validate_run(self.run, jobs)

    def test_rejects_product_or_duplicate_path(self):
        paths = list(policy.ALLOWED)
        for changed in (paths + ['CMakeLists.txt'], paths + paths[:1]):
            with self.assertRaises(ValueError):
                policy.validate_paths(changed)

    def test_only_known_graphics_failure_is_admitted(self):
        policy.validate_graphics_failure({'passed': False, 'error': 'Timed out waiting for fraction-wide-restored; screen'})
        for result in ({'passed': True, 'error': 'Timed out waiting for fraction-wide-restored; screen'},
                       {'passed': False, 'error': 'other failure'}):
            with self.assertRaises(ValueError):
                policy.validate_graphics_failure(result)

    def test_rejects_tampered_retained_binary(self):
        import json
        import tempfile
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in policy.INPUTS:
                (root / name).write_bytes(b'tampered')
            identity = {'source_commit': policy.SOURCE, 'harness_commit': policy.HARNESS,
                        'producer_run': 51394699351, 'configuration': 'Debug', 'files': policy.INPUTS}
            (root / 'identity.json').write_text(json.dumps(identity), encoding='utf-8')
            with self.assertRaisesRegex(ValueError, 'Input hash mismatch'):
                policy.validate_artifacts(root, root)

    def test_rejects_missing_input_inventory(self):
        import tempfile
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaises(ValueError):
                policy.validate_artifacts(directory, directory)


if __name__ == '__main__':
    unittest.main()
