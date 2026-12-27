# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Adversarial offline contracts for retained 0.9.1 graphics qualification."""
import copy
import hashlib
import io
import json
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from tools.ci import graphics_recovery_091 as policy


def write_json(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value), encoding='utf-8')


def original_run():
    run = {'id': policy.RUN, 'run_attempt': 1, 'repository': {'full_name': 'ttldtor/reader'},
           'head_sha': policy.SOURCE, 'event': 'workflow_dispatch', 'path': '.github/workflows/release.yml',
           'status': 'completed', 'conclusion': 'failure'}
    rows = [{'name': name, 'status': 'completed', 'conclusion': conclusion}
            for name, conclusion in (('validate', 'success'), ('terminal-pixels', 'skipped'), ('draft', 'skipped'))]
    names = ('Apply and identify the admitted test harness', 'CI helper tests', 'Fetch matching Portals',
             'Configure', 'Build', 'Full CTest', 'Preserve raw inputs after build',
             'Retain raw build and packaging inputs', 'UI and paged-reader smoke',
             'Record completed qualification gates', 'Preserve qualification evidence')
    for platform in ('windows', 'linux'):
        for config in ('Release', 'Debug'):
            steps = [{'name': name, 'conclusion': 'success'} for name in names]
            if config == 'Release':
                steps.append({'name': 'Package Release', 'conclusion': 'success'})
            steps.append({'name': 'Native Markdown graphics smoke', 'conclusion': 'failure'})
            rows.append({'name': policy.native_name(platform, config), 'status': 'completed',
                         'conclusion': 'failure', 'steps': steps})
    return run, {'jobs': rows}


class AdmissionTests(unittest.TestCase):
    def test_malformed_json_and_top_level_metadata_are_rejected(self):
        for run, jobs in (([], {}), ({}, [])):
            with self.assertRaises(ValueError):
                policy.validate_run(run, jobs)
        with self.assertRaises(ValueError):
            policy.validate_metadata([])
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / 'broken.json'
            path.write_text('{broken')
            with self.assertRaises(ValueError):
                policy.read_json(path)

    def test_expected_original_run(self):
        policy.validate_run(*original_run())
        policy.validate_paths(list(policy.ALLOWED))

    def test_rejects_wrong_run_source_repository_attempt_event_and_workflow(self):
        for field, value in (('id', 1), ('head_sha', 'bad'), ('run_attempt', 2), ('event', 'push'),
                             ('repository', {'full_name': 'other/repo'}), ('path', 'other.yml'),
                             ('conclusion', 'success'), ('status', 'in_progress')):
            with self.subTest(field=field), self.assertRaises(ValueError):
                run, jobs = original_run()
                run[field] = value
                policy.validate_run(run, jobs)

    def test_rejects_unfinished_missing_duplicate_and_wrong_gates(self):
        for mode in ('incomplete', 'missing', 'duplicate', 'ctest-failure', 'missing-ui', 'duplicate-ui', 'draft-success'):
            run, jobs = original_run()
            native = jobs['jobs'][3]
            if mode == 'incomplete':
                native['status'] = 'in_progress'
            elif mode == 'missing':
                jobs['jobs'].pop()
            elif mode == 'duplicate':
                jobs['jobs'].append(copy.deepcopy(native))
            elif mode == 'ctest-failure':
                native['steps'][5]['conclusion'] = 'failure'
            elif mode == 'missing-ui':
                native['steps'] = [s for s in native['steps'] if s['name'] != 'UI and paged-reader smoke']
            elif mode == 'duplicate-ui':
                native['steps'].append({'name': 'UI and paged-reader smoke', 'conclusion': 'success'})
            else:
                jobs['jobs'][2]['conclusion'] = 'success'
            with self.subTest(mode=mode), self.assertRaises(ValueError):
                policy.validate_run(run, jobs)

    def test_rejects_product_dependency_missing_and_duplicate_paths(self):
        paths = list(policy.ALLOWED)
        for changed in (paths + ['src/main.cpp'], paths + ['cmake/Portals.cmake'], paths[:-1], paths + paths[:1]):
            with self.subTest(paths=changed), self.assertRaises(ValueError):
                policy.validate_paths(changed)

    def test_only_known_graphics_observation_failure_is_admitted(self):
        policy.validate_graphics_failure({'passed': False, 'error': 'Timed out waiting for fraction-narrow-ready; screen: example'}, 'windows')
        policy.validate_graphics_failure({'passed': False, 'error': 'fraction-narrow-ready: timed out\nexample'}, 'linux')
        for result in ({'passed': True}, {'passed': False, 'error': 'SIXEL palette changed'}, [], {}):
            with self.subTest(result=result), self.assertRaises(ValueError):
                policy.validate_graphics_failure(result, 'windows')

    def test_artifact_metadata_is_bound_to_id_digest_run_and_source(self):
        pin = {'id': 7, 'digest': 'sha256:' + '1' * 64}
        row = {'name': 'inputs-windows-Debug', **pin, 'expired': False,
               'workflow_run': {'id': policy.RUN, 'head_sha': policy.SOURCE}}
        metadata = {'total_count': 1, 'artifacts': [row]}
        with patch.object(policy, 'PINS', {'windows-Debug': {'artifacts': {row['name']: pin}}}):
            policy.validate_metadata(metadata)
            for field, value in (('id', 8), ('digest', 'sha256:bad'), ('expired', True),
                                 ('workflow_run', {'id': 1, 'head_sha': policy.SOURCE}),
                                 ('workflow_run', {'id': policy.RUN, 'head_sha': 'bad'}), ('name', 'other')):
                changed = copy.deepcopy(metadata)
                changed['artifacts'][0][field] = value
                with self.subTest(field=field, value=value), self.assertRaises(ValueError):
                    policy.validate_metadata(changed)
            for rows in ([], [row, row]):
                with self.assertRaises(ValueError):
                    policy.validate_metadata({'total_count': len(rows), 'artifacts': rows})


class RetainedFilesTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.inputs, self.evidence = self.root / 'inputs', self.root / 'evidence'
        (self.inputs / 'build').mkdir(parents=True)
        self.log = ''.join(f'{i}/83 Testing: reader.case_{i}\nTest Passed.\n' for i in range(1, 84))
        (self.inputs / 'build/reader.exe').write_bytes(b'original executable')
        (self.inputs / 'build/pdfium.dll').write_bytes(b'original library')
        (self.inputs / 'LastTest.log').write_text(self.log, encoding='utf-8')
        files = {p.relative_to(self.inputs).as_posix(): policy.digest(p) for p in self.inputs.rglob('*') if p.is_file()}
        self.identity = {'source_commit': policy.SOURCE, 'harness_commit': policy.SOURCE,
                         'platform': 'windows', 'configuration': 'Debug', 'build': 'success',
                         'ctest': 'success', 'ctest_log_present': True, 'files': files}
        write_json(self.inputs / 'identity.json', self.identity)
        write_json(self.evidence / 'qualification-evidence/identity.json',
                   {'source_commit': policy.SOURCE, 'harness_commit': policy.SOURCE, 'overlay_blobs': {}})
        write_json(self.evidence / 'qualification-evidence/gates.json',
                   {'build_ctest': 'success', 'ui': 'success', 'native_graphics': 'failure'})
        log = self.evidence / 'reader-build/Testing/Temporary/LastTest.log'
        log.parent.mkdir(parents=True)
        log.write_text(self.log, encoding='utf-8')
        for name in policy.UI_FILES:
            write_json(self.evidence / name, {'passed': True, 'executable_sha256': files['build/reader.exe']})
        write_json(self.evidence / 'native-graphics-smoke/result.json',
                   {'passed': False, 'error': 'Timed out waiting for fraction-narrow-ready; screen: example'})
        self.pin = {'identity_sha256': policy.digest(self.inputs / 'identity.json'), 'artifacts': {},
                    'original_overlay_blobs': {}, 'evidence': {p.relative_to(self.evidence).as_posix(): policy.digest(p)
                    for p in self.evidence.rglob('*') if p.is_file()}}
        self.patches = patch.object(policy, 'PINS', {'windows-Debug': self.pin})
        self.patches.start()
        self.addCleanup(self.patches.stop)

    def validate(self):
        return policy.validate_artifacts(self.inputs, self.evidence, 'windows', 'Debug')

    def test_retained_suite_is_accepted_and_records_provenance(self):
        result = self.validate()
        self.assertEqual(result['original_ctest_passed'], 83)
        self.assertEqual(result['reader_sha256'], self.identity['files']['build/reader.exe'])

    def test_rejects_modified_binary_library_log_and_extra_file(self):
        for name in ('build/reader.exe', 'build/pdfium.dll', 'LastTest.log', 'extra.exe'):
            path = self.inputs / name
            saved = path.read_bytes() if path.exists() else None
            path.write_bytes(b'changed')
            with self.subTest(name=name), self.assertRaises(ValueError):
                self.validate()
            if saved is None:
                path.unlink()
            else:
                path.write_bytes(saved)

    def test_rejects_changed_identity_even_if_internal_manifest_matches(self):
        self.identity['source_commit'] = 'bad'
        write_json(self.inputs / 'identity.json', self.identity)
        with self.assertRaisesRegex(ValueError, 'identity hash'):
            self.validate()

    def test_rejects_tampered_ui_evidence(self):
        write_json(self.evidence / policy.UI_FILES[0], {'passed': False})
        with self.assertRaisesRegex(ValueError, 'Evidence hash'):
            self.validate()

    def test_rejects_failed_ui_even_with_matching_fixture_hash(self):
        name = policy.UI_FILES[0]
        write_json(self.evidence / name, {'passed': False})
        self.pin['evidence'][name] = policy.digest(self.evidence / name)
        with self.assertRaisesRegex(ValueError, 'Failed original UI'):
            self.validate()

    def test_rejects_wrong_source_or_unqualified_retained_build(self):
        for field, value in (('source_commit', 'bad'), ('harness_commit', 'bad'), ('ctest', 'failure'),
                             ('build', 'failure'), ('ctest_log_present', False), ('configuration', 'Release')):
            changed = {**self.identity, field: value}
            write_json(self.inputs / 'identity.json', changed)
            self.pin['identity_sha256'] = policy.digest(self.inputs / 'identity.json')
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.validate()

    def test_rejects_missing_or_duplicate_ctest_and_failed_case(self):
        for log in (self.log.replace('83/83 Testing:', '82/83 Testing:'),
                    self.log.replace('reader.case_83', 'reader.case_82'),
                    self.log.replace('Test Passed.', 'Test Failed.', 1), self.log[:-40]):
            with self.assertRaises(ValueError):
                policy.validate_ctest(log)

    def test_rejects_unsafe_or_colliding_manifest_paths(self):
        for files in ({'../escape': '1' * 64}, {'/absolute': '1' * 64}, {'C:/escape': '1' * 64}, {'build\\reader.exe': '1' * 64},
                      {'a': '1' * 64, 'A': '2' * 64}, {'build/reader.exe': 'bad'}):
            with self.subTest(files=files), self.assertRaises(ValueError):
                policy.validate_inventory(self.inputs, files)


class PackageTests(unittest.TestCase):
    def test_archive_bytes_and_contained_executable_are_independently_bound(self):
        for platform in ('windows', 'linux'):
            with self.subTest(platform=platform), tempfile.TemporaryDirectory() as temp:
                directory = Path(temp)
                content = b'original executable'
                if platform == 'windows':
                    archive = directory / 'reader.zip'
                    with zipfile.ZipFile(archive, 'w') as package:
                        package.writestr('reader-v0.9.1/reader.exe', content)
                else:
                    archive = directory / 'reader.tar.gz'
                    with tarfile.open(archive, 'w:gz') as package:
                        member = tarfile.TarInfo('reader-v0.9.1/reader')
                        member.size = len(content)
                        package.addfile(member, io.BytesIO(content))
                (directory / 'SHA256SUMS').write_text(policy.digest(archive) + '  ' + archive.name + '\n')
                pin = {'archive': archive.name, 'files': {p.name: policy.digest(p) for p in directory.iterdir()}}
                with patch.object(policy, 'PINS', {platform + '-Release': {'package': pin}}):
                    policy.validate_package(directory, platform, hashlib.sha256(content).hexdigest())
                    with self.assertRaisesRegex(ValueError, 'packaged executable'):
                        policy.validate_package(directory, platform, '0' * 64)
                    archive.write_bytes(b'changed archive')
                    with self.assertRaisesRegex(ValueError, 'Package hash'):
                        policy.validate_package(directory, platform, hashlib.sha256(content).hexdigest())


if __name__ == '__main__':
    unittest.main()
