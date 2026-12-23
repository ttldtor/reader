# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Admission policy for the fixed 0.6.1 graphics continuation.

The workflow supplies GitHub run/jobs JSON and downloaded artifact directories.
Returns provenance or raises ValueError; it performs no writes, network or builds.
"""
import hashlib
import json
import xml.etree.ElementTree as ET
from pathlib import Path

SOURCE = '4fa665034332cf1d6be7a463fb6ba3eaba1ae337'
HARNESS = '03e8b33acba14771eec52a4f5c59ca1d7d5de578'
RUN = 51402357071
INPUTS = {
    'reader.exe': 'a24494c90a53cacb771e8f1a4b6d5696edd6f0e49e4b3c8406ed7e2b9ce988cc',
    'reader_library_service_tests.exe': '60609ff75b72e3123f6f8f15f1442955227e803948863a19bf5a2179dda138cf',
    'pdfium.dll': 'b9324fe77556753e24443b8ff1d03b39a3aa01ccd6e56e7debb82922438e8965',
    'CMakeCache.txt': '175db5d084f84a5911206991b69e21c47ba2464a4d2e5b5af5f084752a9b3a69',
}
EVIDENCE = {
    'recovery-evidence/identity.json': '14afc3beac494e0f9211b647fdff8ef1af61db869243d1e679ad270f8872a6b2',
    'recovery-evidence/gates.json': '14d443bc2e35db5777cf551354aa675b38d5a5f54c2cbaa32bd462ee44c91d6f',
    'recovery-evidence/ctest.xml': '763b3ec1d04aed66f7377489b859763a7e32b8352c65682df583a0ca68fc1e4f',
    'ui-settings/summary.json': 'ab316b952466efe8e321cb61a037b1fee7807512608230e5f9ee3f4ee6cacaeb',
    'ui-keymaps/summary.json': 'e7989d4c49237d42e4796639ecdc9e1b9baa74bc3bb8c8758ef0f4128059ab18',
    'ui-themes/summary.json': '06e62708183858adc393ead947a6546c0517da822affc6794d17696949565b40',
    'ui-ux/summary.json': 'aa22aeb32b13323df0f7477139645b5d8ee0eaa5bb8e1df766e961190a640e53',
    'two-page-smoke/summary.json': '27be27b0b4f1c93b8fa99d30b784301884d0507be4d3ed81f45c5044aeaa67c0',
    'pdf-smoke/result.json': '13324782eb4ba1858c356170cce6792d25c89da8d8169de3efa2efe10aeff309',
    'djvu-smoke/result.json': '710b8a9f9af3682f68a89d85510ccbb134294efa1d2c1110fd97bb110916fefb',
    'comic-smoke/result.json': 'b989fb0c69a007f6630b01396f5bf5385faf03abc80fc1797e04cf0c756acf9f',
}
GRAPHICS_FAILURE_HASH = '38fed8d7ca10876d24110a5c6b6614b08713e4336c5536a11fc66941ddfe8bea'
ALLOWED = frozenset((
    '.github/workflows/release.yml', '.github/workflows/release-061-debug-recovery.yml',
    'docs/releasing.md', 'docs/releasing.ru.md', 'tests/release_harness_contract_tests.py',
    'tests/settings_smoke_contract_tests.py', 'tools/ci/recovery_061.py',
    '.github/workflows/release-061-graphics-continuation.yml',
    'tools/ci/graphics_recovery_061.py', 'tests/graphics_recovery_contract_tests.py',
    'tests/native_graphics_smoke.py', 'tests/native_graphics_contract_tests.py',
))


def require(value, message):
    if not value:
        raise ValueError(message)


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def read_json(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))


def validate_paths(paths):
    require(len(paths) == len(set(paths)) and set(paths) <= ALLOWED, 'Unexpected harness path')
    require({'tests/native_graphics_smoke.py', 'tools/ci/graphics_recovery_061.py',
             '.github/workflows/release-061-graphics-continuation.yml'} <= set(paths), 'Missing continuation paths')


def validate_run(run, jobs):
    require(run.get('id') == RUN and run.get('run_attempt') == 1, 'Wrong run or attempt')
    require(run.get('repository', {}).get('full_name') == 'ttldtor/reader', 'Wrong repository')
    require(run.get('head_sha') == HARNESS and run.get('event') == 'workflow_dispatch', 'Wrong harness')
    require(run.get('path') == '.github/workflows/release-061-debug-recovery.yml', 'Wrong workflow')
    require(run.get('status') == 'completed' and run.get('conclusion') == 'failure', 'Wrong run conclusion')
    rows = jobs['jobs']
    require(len(rows) == 1 and rows[0]['name'] == 'recovery', 'Wrong recovery job')
    job = rows[0]
    require(job['status'] == 'completed' and job['conclusion'] == 'failure', 'Wrong job outcome')
    steps = job['steps']
    require([s['name'] for s in steps if s['conclusion'] == 'failure'] == ['Native Markdown graphics smoke'], 'Unexpected failure')
    for name in ('Validate producer and harness', 'Apply and identify controlled harness', 'Configure', 'Build',
                 'Snapshot Debug inputs before CTest', 'Retain Debug inputs', 'Full serial CTest',
                 'UI and paged-reader smoke', 'Record gate outcomes', 'Preserve recovery evidence'):
        matches = [s for s in steps if s['name'] == name]
        require(len(matches) == 1 and matches[0]['conclusion'] == 'success', 'Missing successful gate: ' + name)


def validate_graphics_failure(result):
    require(result.get('passed') is False and
            result.get('error', '').startswith('Timed out waiting for fraction-wide-restored;'),
            'Unexpected graphics failure')


def validate_artifacts(inputs, evidence):
    inputs, evidence = Path(inputs), Path(evidence)
    require({p.name for p in inputs.iterdir()} == set(INPUTS) | {'identity.json'}, 'Wrong input inventory')
    identity = read_json(inputs / 'identity.json')
    require(identity == {'source_commit': SOURCE, 'harness_commit': HARNESS, 'producer_run': 51394699351,
                         'configuration': 'Debug', 'files': INPUTS}, 'Wrong input identity')
    for name, expected in INPUTS.items():
        require(digest(inputs / name) == expected, 'Input hash mismatch: ' + name)
    for name, expected in EVIDENCE.items():
        require(digest(evidence / name) == expected, 'Evidence hash mismatch: ' + name)
    failure = evidence / 'native-graphics-smoke/result.json'
    require(digest(failure) == GRAPHICS_FAILURE_HASH, 'Graphics failure hash mismatch')
    validate_graphics_failure(read_json(failure))
    record = read_json(evidence / 'recovery-evidence/identity.json')
    require(record['source_commit'] == SOURCE and record['harness_commit'] == HARNESS and
            record['tag'] == 'v0.6.1' and record['producer_run'] == 51394699351 and
            record['producer_harness'] == '99be2283183606ce12bc4ccdccde86c50b98f38f', 'Wrong recovery identity')
    gates = read_json(evidence / 'recovery-evidence/gates.json')
    require(gates == {'build': 'success', 'ctest': 'success', 'ui': 'success', 'native_graphics': 'failure'}, 'Wrong gates')
    suite = ET.parse(evidence / 'recovery-evidence/ctest.xml').getroot()
    cases = suite.findall('.//testcase')
    names = [case.get('name') for case in cases]
    expected = record['producer_validation']['expected_test_names']
    require(len(cases) == 80 and len(set(names)) == 80 and set(names) == set(expected), 'Wrong CTest inventory')
    require(all(case.get('status') == 'run' and not any(case.find(n) is not None for n in ('failure', 'error', 'skipped')) for case in cases), 'CTest failure')
    for name in list(EVIDENCE)[3:]:
        require(read_json(evidence / name).get('passed') is True, 'Failed UI summary: ' + name)
    return {'source_commit': SOURCE, 'recovery_harness': HARNESS, 'recovery_run': RUN,
            'reader_sha256': INPUTS['reader.exe'], 'tests': len(cases)}
