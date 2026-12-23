# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Fixed Reader0.6.1 WindowsDebug recovery policy, imported by its workflow.
No CLI, network, builds or writes. Inputs are authenticated GitHub run/job JSON,
retained producer identity/CTest log, and locally verified Git changed paths.
Returns bounded provenance metadata or raises ValueError on any mismatch.
Offline callers: tests/release_harness_contract_tests.py.
"""
import re

SOURCE_COMMIT = '4fa665034332cf1d6be7a463fb6ba3eaba1ae337'
TAG = 'v0.6.1'
PRODUCER_RUN = 51394699351
PRODUCER_HARNESS = '99be2283183606ce12bc4ccdccde86c50b98f38f'
TEST_COUNT = 80
FAILED_TEST = 'reader.library_service'
REQUIRED_PROFILES = (
    'native (windows-2022, windows, Release)',
    'native (ubuntu-24.04, linux, Release)',
    'native (ubuntu-24.04, linux, Debug)',
)
DEBUG_PROFILE = 'native (windows-2022, windows, Debug)'
ALLOWED_HARNESS_PATHS = frozenset((
    '.github/workflows/release.yml',
    '.github/workflows/release-061-debug-recovery.yml',
    'docs/releasing.md', 'docs/releasing.ru.md',
    'tests/release_harness_contract_tests.py',
    'tests/settings_smoke_contract_tests.py',
    'tools/ci/recovery_061.py',
))
PRODUCER_BLOBS = {
    'tests/release_harness_contract_tests.py': '1bea9190378466839a12b2a60aaf942e9b8ad3da',
    'tests/settings_smoke_contract_tests.py': '8484d3e11ce2ef1ef0502e5f2ac05dbe3460f6d1',
    'tools/release/package.py': '2c58c2f725357b6fcfa7e511d534776491d98d6b',
    'tools/ci/test_release_helpers.py': '6fef37c48bc5466d44e83a042df3309cbc92128a',
    '.github/workflows/release.yml': 'bd55171096ca870c6e30d7385934c835086dc588',
    'tests/comic_smoke.py': 'd8345323b60e4a595bdc8eabf92d18c63e8d2d81',
    'tests/comic_palette_contract_tests.py': 'b8b8f136fbbaed1b07fdf9c61a8f3da019b145e0',
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def validate_harness_paths(paths):
    """Require the exact reviewed seven-file continuation; admit no product inputs."""
    require(len(paths) == len(set(paths)), 'Duplicate changed path')
    require(set(paths) == ALLOWED_HARNESS_PATHS, 'Unexpected recovery harness delta')


def _validate_producer(run, jobs, identity, last_test):
    """Admit only the pinned failed producer and the single known deadline failure."""
    require(run.get('id') == PRODUCER_RUN and run.get('run_attempt') == 1, 'Wrong producer attempt')
    require(run.get('repository', {}).get('full_name') == 'ttldtor/reader', 'Wrong repository')
    require(run.get('head_sha') == PRODUCER_HARNESS, 'Wrong producer harness')
    require(run.get('event') == 'workflow_dispatch' and run.get('path') == '.github/workflows/release.yml',
            'Wrong producer workflow')
    require(run.get('status') == 'completed' and run.get('conclusion') == 'failure', 'Producer must remain failed')
    rows = jobs['jobs'] if isinstance(jobs, dict) else jobs
    by_name = {job['name']: job for job in rows}
    require(len(by_name) == len(rows), 'Duplicate job identity')
    expected = set(REQUIRED_PROFILES) | {DEBUG_PROFILE, 'validate', 'draft'}
    require(set(by_name) == expected, 'Unexpected producer profiles')
    for name in (*REQUIRED_PROFILES, 'validate'):
        require(by_name[name]['status'] == 'completed' and by_name[name]['conclusion'] == 'success',
                'Required producer gate did not pass: ' + name)
    require(by_name['draft']['conclusion'] == 'skipped', 'Unexpected producer publication gate')
    debug = by_name[DEBUG_PROFILE]
    require(debug['status'] == 'completed' and debug['conclusion'] == 'failure', 'Wrong failed profile')
    failed_steps = [step['name'] for step in debug['steps'] if step['conclusion'] == 'failure']
    require(failed_steps == ['Build and full CTest'], 'Unexpected Debug failure stage')
    require(identity.get('source_commit') == SOURCE_COMMIT and identity.get('harness_commit') == PRODUCER_HARNESS,
            'Retained source/harness mismatch')
    require(identity.get('overlay_blobs') == PRODUCER_BLOBS, 'Retained overlay mismatch')
    headers = list(re.finditer(r'(?m)^(\d+)/(\d+) Test: ([^\r\n]+)\r?$', last_test))
    require(len(headers) == TEST_COUNT, 'Incomplete retained CTest log')
    require({int(m[1]) for m in headers} == set(range(1, TEST_COUNT+1)) and
            all(int(m[2]) == TEST_COUNT for m in headers), 'Unexpected CTest numbering')
    names = set()
    failed = []
    for index, header in enumerate(headers):
        name = header[3]
        require(name not in names, 'Duplicate CTest name')
        names.add(name)
        section = last_test[header.end():headers[index+1].start() if index+1 < len(headers) else len(last_test)]
        pieces = section.split('<end of output>', 1)
        require(len(pieces) == 2, 'Incomplete test output')
        outcomes = re.findall(r'(?m)^Test (Passed|Failed)\.\r?$', pieces[1])
        require(len(outcomes) == 1, 'Missing or ambiguous test outcome')
        if outcomes[0] == 'Failed':
            require('Library worker exceeded the test deadline' in pieces[0], 'Unexpected failing-test output')
            failed.append(name)
    require(failed == [FAILED_TEST], 'Unexpected failed test set')
    return {'producer_run': PRODUCER_RUN, 'source_commit': SOURCE_COMMIT,
            'producer_harness': PRODUCER_HARNESS, 'prior_tests': TEST_COUNT,
            'prior_passed': TEST_COUNT-1, 'failed_test': FAILED_TEST,
            'other_successful_profiles': list(REQUIRED_PROFILES), 'expected_test_names': sorted(names),
            'recovery_scope': 'Windows Debug only; full serial CTest and all UI; no Release rebuild'}


def validate_producer(run, jobs, identity, last_test):
    """Return the pinned producer coverage or reject malformed/mismatched evidence."""
    try:
        return _validate_producer(run, jobs, identity, last_test)
    except (KeyError, TypeError, AttributeError, IndexError) as error:
        raise ValueError('Malformed producer evidence') from error
