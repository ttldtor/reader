"""Bounded Reader0.11.0 qualification recovery admission.

Imported by inline Python in release-0110-test-recovery.yml. Inputs are saved
producer run/jobs and retained-input folders; returns validated receipts without
mutating them. Raises ValueError/OSError on identity, inventory or coverage gaps.
Unit command: python -m unittest discover -s tools/ci -p test_recovery_0110.py.
No network, build, subprocess or user-state access occurs in this module.
"""
from pathlib import Path, PurePosixPath
import hashlib
import json
import os
import re

SOURCE = '2abb555cdc6f36031d6cf76a99161fd6ffbc16a5'
TAG = 'v0.11.0'
TAG_OBJECT = 'a18591b86d9dbdf836dbba4445d11f7112f63233'
PRODUCER = 52611069215
FAILED_TEST = 'reader.portals_document'
ALLOWED = {
    '.github/workflows/release-0110-test-recovery.yml',
    'tools/ci/recovery_0110.py', 'tools/ci/test_recovery_0110.py',
    'tests/portals_document_tests.cpp', 'docs/releasing.md', 'docs/releasing.ru.md',
}


def require(value, message):
    if not value:
        raise ValueError(message)


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def read(path):
    return json.loads(Path(path).read_text(encoding='utf-8-sig'))


def validate_paths(paths):
    require(bool(paths) and set(paths) <= ALLOWED, 'Recovery changes product or unreviewed inputs')
    require('tests/portals_document_tests.cpp' in paths, 'Missing corrected test source')


def validate_producer(run, jobs):
    require(run.get('id') == PRODUCER and run.get('head_sha') == SOURCE and
            run.get('run_attempt') == 1 and run.get('event') == 'workflow_dispatch' and
            run.get('path') == '.github/workflows/release.yml' and
            run.get('status') == 'completed' and run.get('conclusion') == 'failure',
            'Unexpected producer identity/result')
    expected = {f'native ({osname}, {platform}, {config})'
                for osname, platform in [('windows-2022', 'windows'), ('ubuntu-24.04', 'linux')]
                for config in ('Debug', 'Release')}
    native = [job for job in jobs['jobs'] if job['name'].startswith('native (')]
    require(len(native) == 4 and {job['name'] for job in native} == expected, 'Missing native profile')
    for job in native:
        require(job.get('conclusion') == 'failure', 'Unexpected native result')
        steps = {step['name']: step for step in job['steps']}
        require(steps.get('Build', {}).get('conclusion') == 'success', 'Missing successful original build')
        require(steps.get('Full CTest', {}).get('conclusion') == 'failure', 'Unexpected failed gate')
        failed = {step['name'] for step in job['steps'] if step.get('conclusion') == 'failure'}
        require(failed == {'Full CTest'}, 'Additional producer failure')
        require(steps.get('Retain raw build and packaging inputs', {}).get('conclusion') == 'success',
                'Missing retained runtime')
    return {'producer_run': PRODUCER, 'source_commit': SOURCE, 'profiles': sorted(expected)}


def validate_test_log(text):
    entries = list(re.finditer(r'(?m)^(\d+)/(\d+) Testing: ([^\r\n]+)', text))
    require(len(entries) == 87 and {int(m[1]) for m in entries} == set(range(1, 88)) and
            {int(m[2]) for m in entries} == {87}, 'Incomplete original CTest inventory')
    passed = []
    failed = []
    for index, match in enumerate(entries):
        section = text[match.end():entries[index + 1].start() if index + 1 < len(entries) else len(text)]
        name = match[3].strip()
        require(('Test Passed.' in section) != ('Test Failed.' in section), 'Ambiguous test outcome')
        if 'Test Failed.' in section:
            require(name == FAILED_TEST and 'SDK document check failed at line 167' in section,
                    'Failure does not match the obsolete tree fixture')
            failed.append(name)
        else:
            passed.append(name)
    require(len(passed) == 86 and len(set(passed)) == 86 and failed == [FAILED_TEST],
            'Unexpected CTest failure coverage')
    return {'passed_names': passed, 'failed_names': failed, 'passed_count': 86}


def validate_retained(root, platform, config):
    root = Path(root)
    require(platform in {'windows', 'linux'} and config in {'Debug', 'Release'}, 'Unknown profile')
    identity = read(root / 'identity.json')
    require(identity.get('source_commit') == SOURCE and identity.get('harness_commit') == SOURCE and
            identity.get('platform') == platform and identity.get('configuration') == config and
            identity.get('build') == 'success' and identity.get('ctest') == 'failure' and
            identity.get('ctest_log_present') is True, 'Retained producer identity mismatch')
    files = identity.get('files', {})
    require(bool(files), 'Missing retained manifest')
    for name in files:
        path = PurePosixPath(name)
        require(not path.is_absolute() and '..' not in path.parts and ':' not in name and
                '\\' not in name and '.git' not in path.parts, 'Unsafe retained path')
    paths = [path for path in root.rglob('*') if path.is_file()]
    require(not any(path.is_symlink() for path in root.rglob('*')), 'Retained symlink')
    actual = [path.relative_to(root).as_posix() for path in paths if path.relative_to(root).as_posix() != 'identity.json']
    normalize = str.casefold if os.name == 'nt' else lambda value: value
    require(len({normalize(name) for name in files}) == len(files) and
            len({normalize(name) for name in actual}) == len(actual) and
            {normalize(name) for name in actual} == {normalize(name) for name in files},
            'Retained inventory mismatch')
    for name, value in files.items():
        require(digest(root / name) == value, 'Retained bytes changed: ' + name)
    exe = 'reader.exe' if platform == 'windows' else 'reader'
    for name in ('build/' + exe, 'build/CMakeCache.txt', 'LastTest.log'):
        require(name in files, 'Missing retained input: ' + name)
    coverage = validate_test_log((root / 'LastTest.log').read_text(encoding='utf-8-sig'))
    cache = dict((line.split(':', 1)[0], line.split('=', 1)[1])
                 for line in (root / 'build/CMakeCache.txt').read_text(encoding='utf-8-sig').splitlines()
                 if not line.startswith(('#', '//')) and ':' in line and '=' in line)
    require(cache.get('CMAKE_BUILD_TYPE') == config and cache.get('CMAKE_PROJECT_VERSION') == '0.11.0',
            'Retained version/configuration mismatch')
    require(cache.get('READER_PORTALS_PROVIDER') == ('SOURCE' if config == 'Debug' else 'PACKAGE'),
            'Retained SDK provider mismatch')
    require(all(cache.get('READER_ENABLE_NATIVE_' + key) == 'ON' for key in ('MATH', 'DIAGRAMS', 'PLOTS')),
            'Retained graphics options mismatch')
    return {'source_commit': SOURCE, 'producer_run': PRODUCER, 'platform': platform,
            'configuration': config, 'executable_sha256': files['build/' + exe],
            'original_cache_sha256': files['build/CMakeCache.txt'], 'original_ctest': coverage}
