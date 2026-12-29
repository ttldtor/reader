# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Offline adversarial tests for the 0.10.0 Linux Debug recovery policy."""
import copy
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from tools.ci import recovery_0100 as policy


def evidence(complete=False):
    run = {'id': 52554326291, 'run_attempt': 1, 'repository': {'full_name': 'ttldtor/reader'},
           'head_sha': 'e407c9d0f251e99aae0108e3d79f32f988cac596', 'event': 'workflow_dispatch',
           'path': '.github/workflows/release.yml', 'status': 'completed' if complete else 'in_progress',
           'conclusion': 'failure' if complete else None}
    rows = [{'name': 'validate', 'status': 'completed', 'conclusion': 'success'},
            {'name': policy.DEBUG_PROFILE, 'databaseId': 162604736879, 'status': 'completed',
             'conclusion': 'failure', 'steps': [
                 {'name': 'Configure', 'status': 'completed', 'conclusion': 'success'},
                 {'name': 'Build', 'status': 'completed', 'conclusion': 'failure'}]}]
    rows.append({'name': policy.WINDOWS_DEBUG_PROFILE, 'databaseId': 162604736859,
                 'status': 'completed', 'conclusion': 'failure', 'steps': [
                     {'name': name, 'status': 'completed', 'conclusion': conclusion}
                     for name, conclusion in (('Build', 'success'), ('Full CTest', 'success'),
                         ('UI and paged-reader smoke', 'failure'), ('Native Markdown graphics smoke', 'skipped'))]})
    rows.extend({'name': name, 'status': 'completed' if complete else 'in_progress',
                 'conclusion': 'success' if complete else ''} for name in policy.OTHER_PROFILES)
    if complete:
        rows.extend({'name': name, 'status': 'completed', 'conclusion': 'skipped'}
                    for name in ('terminal-pixels', 'draft'))
    return run, {'headSha': run['head_sha'], 'jobs': rows}


def ninja():
    build = 'pool reader_release_link\n  depth = 1\n\n'
    for target in policy.TARGETS:
        build += (f'build {target} | {target}.extra: CXX_EXECUTABLE_LINKER__{target}_Debug obj.o\n'
                  '  POST_BUILD = copy\n  pool = reader_release_link\n\n')
    return build, 'rule CXX_EXECUTABLE_LINKER__reader_Debug\n  command = c++\n'


class ProducerTests(unittest.TestCase):
    def test_in_progress_and_final(self):
        run, jobs = evidence()
        self.assertFalse(policy.validate_producer(run, jobs)['complete'])
        with self.assertRaises(ValueError):
            policy.validate_producer(run, jobs, require_complete=True)
        run, jobs = evidence(True)
        receipt = policy.validate_producer(run, jobs, require_complete=True)
        self.assertEqual(receipt['producer_conclusion'], 'failure')

    def test_wrong_identity_rejected(self):
        for field, value in (('id', 1), ('head_sha', 'bad'), ('run_attempt', 2),
                             ('event', 'push'), ('path', 'elsewhere'),
                             ('repository', {'full_name': 'other/repo'})):
            with self.subTest(field=field):
                run, jobs = evidence()
                run[field] = value
                with self.assertRaises(ValueError):
                    policy.validate_producer(run, jobs)
        run, jobs = evidence()
        jobs['headSha'] = 'bad'
        with self.assertRaises(ValueError):
            policy.validate_producer(run, jobs)

    def test_failure_and_missing_gates_rejected(self):
        run, jobs = evidence()
        for mutate in (
            lambda j: j['jobs'][1].update(databaseId=1),
            lambda j: j['jobs'][1]['steps'][0].update(conclusion='failure'),
            lambda j: j['jobs'][1]['steps'].pop(),
            lambda j: j['jobs'][3].update(status='completed', conclusion='failure'),
            lambda j: j['jobs'][2].update(databaseId=1),
            lambda j: j['jobs'][2]['steps'][0].update(conclusion='failure'),
            lambda j: j['jobs'][2]['steps'][1].update(conclusion='failure'),
            lambda j: j['jobs'][2]['steps'][2].update(conclusion='success'),
            lambda j: j['jobs'][2]['steps'][3].update(conclusion='success'),
            lambda j: j['jobs'].pop(0),
            lambda j: j['jobs'].append(copy.deepcopy(j['jobs'][0])),
        ):
            altered = copy.deepcopy(jobs)
            mutate(altered)
            with self.assertRaises(ValueError):
                policy.validate_producer(run, altered)
        run, jobs = evidence(True)
        jobs['jobs'].pop()
        with self.assertRaises(ValueError):
            policy.validate_producer(run, jobs, require_complete=True)
        run, jobs = evidence(True)
        run['conclusion'] = 'success'
        with self.assertRaises(ValueError):
            policy.validate_producer(run, jobs, require_complete=True)


class PathsTests(unittest.TestCase):
    def test_allowed_and_rejected_paths(self):
        policy.validate_harness_paths(list(policy.REQUIRED_HARNESS_PATHS))
        policy.validate_harness_paths(list(policy.ALLOWED_HARNESS_PATHS))
        for paths in (list(policy.REQUIRED_HARNESS_PATHS) + ['CMakeLists.txt'],
                      list(policy.REQUIRED_HARNESS_PATHS) + ['tests/library_tests.cpp'],
                      list(policy.REQUIRED_HARNESS_PATHS)[:-1],
                      list(policy.REQUIRED_HARNESS_PATHS) * 2):
            with self.subTest(paths=paths), self.assertRaises(ValueError):
                policy.validate_harness_paths(paths)


def retained():
    sha = 'a' * 64
    identity = {'source_commit': policy.SOURCE_COMMIT, 'harness_commit': policy.PRODUCER_HARNESS,
                'platform': 'windows', 'configuration': 'Debug', 'build': 'success', 'ctest': 'success',
                'ctest_log_present': True, 'files': {'build/reader.exe': sha,
                    'build/pdfium.dll': 'b' * 64, 'LastTest.log': 'c' * 64}}
    log = ''.join(f'{i}/87 Test: test-{i}\nOutput:\n<end of output>\nTest Passed.\n' for i in range(1, 88))
    ui = {name: {'passed': True} for name in policy.RETAINED_UI}
    for name in ('document-heading', 'downloaded-books'):
        ui[name]['executable_sha256'] = sha
    return identity, log, ui


class RetainedTests(unittest.TestCase):
    def test_complete_retained_results(self):
        identity, log, ui = retained()
        receipt = policy.validate_windows_retained(identity, log, ui)
        self.assertEqual(receipt['retained_ctest'], 87)
        self.assertEqual(receipt['missing'], ['two-page', 'native-graphics'])
        self.assertEqual(len(receipt['retained_ui']), 10)

    def test_rejects_bad_snapshot_and_ui(self):
        identity, log, ui = retained()
        variants = []
        for field, value in (('source_commit', 'bad'), ('harness_commit', 'bad'), ('platform', 'linux'),
                             ('configuration', 'Release'), ('build', 'failure'), ('ctest', 'failure'),
                             ('ctest_log_present', False)):
            bad = copy.deepcopy(identity)
            bad[field] = value
            variants.append((bad, log, ui))
        bad = copy.deepcopy(identity)
        del bad['files']['build/pdfium.dll']
        variants.append((bad, log, ui))
        for name in ('document-heading', 'downloaded-books', 'settings'):
            bad = copy.deepcopy(ui)
            bad[name]['executable_sha256'] = 'f' * 64
            variants.append((identity, log, bad))
        bad = copy.deepcopy(ui)
        del bad['pdf']
        variants.append((identity, log, bad))
        bad = copy.deepcopy(ui)
        bad['comic']['passed'] = False
        variants.append((identity, log, bad))
        variants.extend(((identity, log.replace('87/87 Test:', '86/87 Test:'), ui),
                         (identity, log.replace('Test Passed.', 'Test Failed.', 1), ui),
                         (identity, log.replace('<end of output>', '', 1), ui)))
        for item in variants:
            with self.subTest(item=item), self.assertRaises(ValueError):
                policy.validate_windows_retained(*item)


class NinjaTests(unittest.TestCase):
    def test_real_edges_with_implicit_outputs(self):
        build, rules = ninja()
        self.assertEqual(policy.verify_link_pool(build, rules)['depth'], 1)

    def test_missing_or_invalid_pool_and_edges(self):
        build, rules = ninja()
        invalid = (
            build.replace('pool reader_release_link\n  depth = 1\n', ''),
            build.replace('depth = 1', 'depth = 2'),
            build.replace('pool = reader_release_link', 'pool = other', 1),
            build.replace('CXX_EXECUTABLE_LINKER__reader_Debug', 'phony'),
            build.replace('build reader_pdf_tests |', 'build wrong | reader_pdf_tests'),
            build.replace('CXX_EXECUTABLE_LINKER__reader_Debug', 'CXX_EXECUTABLE_LINKER__other_Debug'),
            build + 'pool reader_release_link\n  depth = 1\n',
            build + 'build reader: CXX_EXECUTABLE_LINKER__reader_Debug x\n  pool = reader_release_link\n',
        )
        for text in invalid:
            with self.subTest(text=text), self.assertRaises(ValueError):
                policy.verify_link_pool(text, rules)


if __name__ == '__main__':
    unittest.main()
