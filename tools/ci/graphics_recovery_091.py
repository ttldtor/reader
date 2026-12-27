# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Fixed Reader 0.9.1 retained graphics admission policy.

release-091-graphics-continuation.yml imports these helpers with GitHub run,
job/artifact metadata and downloaded artifact directories. They return provenance
or raise ValueError/OSError for missing, malformed or mismatched inputs. No CLI,
network, writes, builds, packaging or process launch is performed here.
"""
import hashlib
import json
import re
import tarfile
import zipfile
from pathlib import Path, PurePosixPath

SOURCE = '6cb02b274556c55ca9814df4142b8c0c90c11d01'
RUN = 52181273272
TAG = 'v0.9.1'
ALLOWED = frozenset((
    '.github/workflows/release-091-graphics-continuation.yml',
    'tools/ci/graphics_recovery_091.py', 'tests/graphics_recovery_091_contract_tests.py',
    'tests/native_graphics_smoke.py', 'tests/native_graphics_contract_tests.py',
    'docs/releasing.md', 'docs/releasing.ru.md',
))
UI_FILES = tuple(f'ui-{name}/summary.json' for name in ('settings', 'keymaps', 'themes', 'ux', 'opds')) + (
    'pdf-smoke/result.json', 'djvu-smoke/result.json', 'comic-smoke/result.json',
    'two-page-smoke/summary.json', 'document-heading-smoke/summary.json',
    'downloaded-books-smoke/summary.json',
)
# Original attempt-1 artifacts and qualification evidence; product bytes are immutable.
PINS = {
    "windows-Release": {
        "artifacts": {
            "inputs-windows-Release": {
                "id": 18004587319,
                "digest": "sha256:2d04f17bd2e68223109f7d7e21f80e529566510fe844327b8a77a493de444f76"
            },
            "qualification-windows-Release": {
                "id": 18004633767,
                "digest": "sha256:cd80f7c8635f2410dedf3e5a8e20e620c32dce485c5232ba977dfdd47d3a7360"
            },
            "reader-windows": {
                "id": 18004577418,
                "digest": "sha256:a3a124fe4b804659a49c659f464ec88212c65b7c725d0fd758ebdc8676b1ff85"
            }
        },
        "identity_sha256": "37bdd19f5115be4d6f712da27228af82f55224dfc9e293bc886259a06971c4ba",
        "reader_sha256": "f011b3bf4dddb33871b23ee356e8aa34a72e6399962afaac915c46d81a7a30ae",
        "original_overlay_blobs": {
            "tests/library_service_tests.cpp": "70f46e407e95983829c6e9ac7f7f0748c02468a6",
            "tests/library_tests.cpp": "aaafa56e012b93b76b9fd793e75aaf3f9ef5b3c8",
            "tools/ci/test_release_helpers.py": "060651b672a9e23283cf428dd3b81ce357145ed2",
            "tools/release/package.py": "d292fbfb2483529d4d94b128b356613b5a30611f",
            "tests/release_harness_contract_tests.py": "f0dcdc48edc295e1e74d54808367b2db08a7ca24",
            "tests/settings_smoke_contract_tests.py": "4a90789bc9a17f9189e0123c5fdf7bb826d3e45d",
            ".github/workflows/release.yml": "3a1f7143e36d67085c96a5dec4cfa1aa9fbbf0e9",
            "tests/position_tests.cpp": "7682c11386beaa266bbb5d23b9d97378eb6cf383",
            "tests/comic_smoke.py": "d8345323b60e4a595bdc8eabf92d18c63e8d2d81",
            "tests/portals_host_tests.cpp": "9a8c8ffaced93054e34d60f0729db57e5510ab35",
            "tests/comic_palette_contract_tests.py": "b8b8f136fbbaed1b07fdf9c61a8f3da019b145e0"
        },
        "evidence": {
            "qualification-evidence/identity.json": "49030bfd128e6aeadd4f9531591cfc47dd38b1fa757f341c596d8b47842c94d5",
            "qualification-evidence/gates.json": "e956a3026f837b5f11fa76a42896279a9f392f6b50f136d86e34bdb5d517951a",
            "reader-build/Testing/Temporary/LastTest.log": "9f364209b525e7efadc8f2e584c07aa19f81c9c4f5fc0b9344e7a77823a040a9",
            "native-graphics-smoke/result.json": "d91031de13b893d98b7f1314e55fb3fb4a64e09c2b813a2b7f3f56d3cefcf0c2",
            "ui-settings/summary.json": "ab316b952466efe8e321cb61a037b1fee7807512608230e5f9ee3f4ee6cacaeb",
            "ui-keymaps/summary.json": "e7989d4c49237d42e4796639ecdc9e1b9baa74bc3bb8c8758ef0f4128059ab18",
            "ui-themes/summary.json": "06e62708183858adc393ead947a6546c0517da822affc6794d17696949565b40",
            "ui-ux/summary.json": "aa22aeb32b13323df0f7477139645b5d8ee0eaa5bb8e1df766e961190a640e53",
            "ui-opds/summary.json": "82b0e252abdbe6b624df3b6ab04854c0ad46a7550a87e38003b54ab861373a2f",
            "pdf-smoke/result.json": "13324782eb4ba1858c356170cce6792d25c89da8d8169de3efa2efe10aeff309",
            "djvu-smoke/result.json": "710b8a9f9af3682f68a89d85510ccbb134294efa1d2c1110fd97bb110916fefb",
            "comic-smoke/result.json": "b989fb0c69a007f6630b01396f5bf5385faf03abc80fc1797e04cf0c756acf9f",
            "two-page-smoke/summary.json": "27be27b0b4f1c93b8fa99d30b784301884d0507be4d3ed81f45c5044aeaa67c0",
            "document-heading-smoke/summary.json": "7dbac9ec994cbac2317a3171e06026e9a8c284f15ae12975d139240e813783fa",
            "downloaded-books-smoke/summary.json": "7ee4d9e1493bf084d8637bd41b6b5b21a59a5856ff94c74d906f277f4526a160"
        },
        "package": {
            "archive": "reader-v0.9.1-windows-x64.zip",
            "files": {
                "reader-v0.9.1-windows-x64.zip": "f50f02861da88c0b56be3d09a20a204236622974afa1e665ccd70cb2b4345daa",
                "SHA256SUMS": "18481bf7d213923c01d51a233e1f5cf41bce29339b6a9795336f2b57ea72e8f7"
            }
        }
    },
    "windows-Debug": {
        "artifacts": {
            "inputs-windows-Debug": {
                "id": 18005750951,
                "digest": "sha256:48e29a6bc743b3eb8adb9a0d4a87c51a8035d106d9f6c822d7eee63f57e4a516"
            },
            "qualification-windows-Debug": {
                "id": 18006111692,
                "digest": "sha256:ad1d06a9129c8e526cb538c6bdbb69f373f39818870d53a5a9f78e05ed540587"
            }
        },
        "identity_sha256": "6494e9c34894b9bde2dc38bb4a0eb2a56d7f666cf7153e3ad953ba0fa7b52c5a",
        "reader_sha256": "c9eeb044bf07e9c58766223dffac6b054ad78ab02e16fbb2fb033fb095f1f04b",
        "original_overlay_blobs": {
            "tools/release/package.py": "d292fbfb2483529d4d94b128b356613b5a30611f",
            "tests/position_tests.cpp": "7682c11386beaa266bbb5d23b9d97378eb6cf383",
            "tests/comic_palette_contract_tests.py": "b8b8f136fbbaed1b07fdf9c61a8f3da019b145e0",
            "tests/portals_host_tests.cpp": "9a8c8ffaced93054e34d60f0729db57e5510ab35",
            "tools/ci/test_release_helpers.py": "060651b672a9e23283cf428dd3b81ce357145ed2",
            ".github/workflows/release.yml": "3a1f7143e36d67085c96a5dec4cfa1aa9fbbf0e9",
            "tests/comic_smoke.py": "d8345323b60e4a595bdc8eabf92d18c63e8d2d81",
            "tests/library_service_tests.cpp": "70f46e407e95983829c6e9ac7f7f0748c02468a6",
            "tests/release_harness_contract_tests.py": "f0dcdc48edc295e1e74d54808367b2db08a7ca24",
            "tests/library_tests.cpp": "aaafa56e012b93b76b9fd793e75aaf3f9ef5b3c8",
            "tests/settings_smoke_contract_tests.py": "4a90789bc9a17f9189e0123c5fdf7bb826d3e45d"
        },
        "evidence": {
            "qualification-evidence/identity.json": "1f47e07ff38036b9049d99cc7e18c34337b356171f680ada66ad5b14df92ce08",
            "qualification-evidence/gates.json": "bbd55e7f853209ca4b2eaac9aeb52e41cd5bacfd2064cd5e64bed4ee3727c814",
            "reader-build/Testing/Temporary/LastTest.log": "6735513d0da200ec8ddd1dea9ff36a83a08981ea921371fe742f2309cff381db",
            "native-graphics-smoke/result.json": "d91031de13b893d98b7f1314e55fb3fb4a64e09c2b813a2b7f3f56d3cefcf0c2",
            "ui-settings/summary.json": "ab316b952466efe8e321cb61a037b1fee7807512608230e5f9ee3f4ee6cacaeb",
            "ui-keymaps/summary.json": "e7989d4c49237d42e4796639ecdc9e1b9baa74bc3bb8c8758ef0f4128059ab18",
            "ui-themes/summary.json": "06e62708183858adc393ead947a6546c0517da822affc6794d17696949565b40",
            "ui-ux/summary.json": "aa22aeb32b13323df0f7477139645b5d8ee0eaa5bb8e1df766e961190a640e53",
            "ui-opds/summary.json": "82b0e252abdbe6b624df3b6ab04854c0ad46a7550a87e38003b54ab861373a2f",
            "pdf-smoke/result.json": "13324782eb4ba1858c356170cce6792d25c89da8d8169de3efa2efe10aeff309",
            "djvu-smoke/result.json": "710b8a9f9af3682f68a89d85510ccbb134294efa1d2c1110fd97bb110916fefb",
            "comic-smoke/result.json": "b989fb0c69a007f6630b01396f5bf5385faf03abc80fc1797e04cf0c756acf9f",
            "two-page-smoke/summary.json": "27be27b0b4f1c93b8fa99d30b784301884d0507be4d3ed81f45c5044aeaa67c0",
            "document-heading-smoke/summary.json": "976f521e3281b899a89a3d5829c8dc8f4c8351ca581389029a41864c0749ccf4",
            "downloaded-books-smoke/summary.json": "2c3bba527d15e28135aab1436681b917a5d5b3499bc8060098dbca0462ff7979"
        }
    },
    "linux-Release": {
        "artifacts": {
            "inputs-linux-Release": {
                "id": 18004207550,
                "digest": "sha256:ee33e1f0df65f5bd0c9b8d330e9c0215a396548249b3ecdb40f7e3ab987071d4"
            },
            "qualification-linux-Release": {
                "id": 18004953768,
                "digest": "sha256:7c191a0a5bd6b23475922f42f934906e7058bdd52728e360ffdc08ea5846c951"
            },
            "reader-linux": {
                "id": 18004852680,
                "digest": "sha256:47e3a710b9ccd491089e136f6a0940d2e9708ed0766c7e954cd3ca24141b3629"
            }
        },
        "identity_sha256": "3447db856f207aae97db20c608be966bfcdeb83a50e9129541fa8fa502c7c4b5",
        "reader_sha256": "ef85e56665426e9ecb7d0b96c71cf59af8d895cade6381a6ec1ca213d48c1b07",
        "original_overlay_blobs": {
            "tools/ci/test_release_helpers.py": "060651b672a9e23283cf428dd3b81ce357145ed2",
            "tests/release_harness_contract_tests.py": "f0dcdc48edc295e1e74d54808367b2db08a7ca24",
            "tests/comic_smoke.py": "d8345323b60e4a595bdc8eabf92d18c63e8d2d81",
            "tests/position_tests.cpp": "7682c11386beaa266bbb5d23b9d97378eb6cf383",
            ".github/workflows/release.yml": "3a1f7143e36d67085c96a5dec4cfa1aa9fbbf0e9",
            "tests/portals_host_tests.cpp": "9a8c8ffaced93054e34d60f0729db57e5510ab35",
            "tests/comic_palette_contract_tests.py": "b8b8f136fbbaed1b07fdf9c61a8f3da019b145e0",
            "tools/release/package.py": "d292fbfb2483529d4d94b128b356613b5a30611f",
            "tests/library_service_tests.cpp": "70f46e407e95983829c6e9ac7f7f0748c02468a6",
            "tests/settings_smoke_contract_tests.py": "4a90789bc9a17f9189e0123c5fdf7bb826d3e45d",
            "tests/library_tests.cpp": "aaafa56e012b93b76b9fd793e75aaf3f9ef5b3c8"
        },
        "evidence": {
            "qualification-evidence/identity.json": "97f03ffb9837d204352228993207c22d693e4b0fbe7ad4f85864399610a28565",
            "qualification-evidence/gates.json": "fe5d7f0e9e24c859b45ec3581aa35d2d3bf199d5b747ac8942ce446de4242ecf",
            "reader-build/Testing/Temporary/LastTest.log": "cbcedf07fd0a48832c21b9c8b5d466d4a9976f5a114650a380a2f6d402adeed3",
            "native-graphics-smoke/result.json": "b2f2c6ba8ad707426bb8470a1f3de81c6bae3be9339e455903c8954f813c1e75",
            "ui-settings/summary.json": "3e8a7245af06af1ac2d2dab9aced320c14f17b143afa8be23155c16ca4aec74a",
            "ui-keymaps/summary.json": "4b2908b17ab2418dc93415c2ac8d36cea3228f2ecf60f53216e2d0352e9d88dd",
            "ui-themes/summary.json": "a8b1c00fc7ff3dd0147729cc84fcb726481a254bc355c921eb9f64f74cc0290e",
            "ui-ux/summary.json": "ebb371ac40219cfa30987b00ce533460f04090fb42d87a021e96edc004d3df02",
            "ui-opds/summary.json": "0687ff1fff6feff28a3237a321acd59fb562572939165fe26f97b93f45222309",
            "pdf-smoke/result.json": "4fe9906e131c542ee6a16b464268885c965a3f636627329c1e4b964e533f5fcf",
            "djvu-smoke/result.json": "123def7227660f668739c9c7ed221e787431fa3d2f7607d1bd48a5681930e47d",
            "comic-smoke/result.json": "c368fd06b3208a520ad985daa0cb46abce6119741e369ef1aa82ce37eb08125c",
            "two-page-smoke/summary.json": "a3bff4c93852da48608d8108feb76489b9804a2cf09a2b14e5e565fff94c1b2c",
            "document-heading-smoke/summary.json": "331ba4b45c6e2fcf2f2f7e463a9255ac8be51862b82e43e887488195a770e21a",
            "downloaded-books-smoke/summary.json": "c516e337caab505c941a40a9d02a9cd73102f7ef462a1c52395a6ef9414808ac"
        },
        "package": {
            "archive": "reader-v0.9.1-linux-x64.tar.gz",
            "files": {
                "reader-v0.9.1-linux-x64.tar.gz": "79ccf7d0abb08282ca1ba8ae811a435078768b21e734d2992ec59e874736c4ac",
                "SHA256SUMS": "09de50b4b04cd399f768659f4d84d2e7d62fc42118a625c31dcecdf18310914c"
            }
        }
    },
    "linux-Debug": {
        "artifacts": {
            "inputs-linux-Debug": {
                "id": 18004424158,
                "digest": "sha256:27e9ac0c282cd9da31c612ae466d2abbc389c5c2a0d0ac239c7ebf19a57879c8"
            },
            "qualification-linux-Debug": {
                "id": 18006110610,
                "digest": "sha256:f94a3858e6fffb6b0260eb8b0c3c54db78f9a570a1a391450c15f7123c91b59a"
            }
        },
        "identity_sha256": "b7fd0c30ede305f7a161ff66e13bff6d74fedcd8c2d6918d702d140b9ae60a69",
        "reader_sha256": "1f4ef6a081cd49e72e1802def0b8dbe13863df7a0a83de749a0bcc0f3291e9a3",
        "original_overlay_blobs": {
            "tests/comic_smoke.py": "d8345323b60e4a595bdc8eabf92d18c63e8d2d81",
            "tests/settings_smoke_contract_tests.py": "4a90789bc9a17f9189e0123c5fdf7bb826d3e45d",
            "tools/ci/test_release_helpers.py": "060651b672a9e23283cf428dd3b81ce357145ed2",
            "tools/release/package.py": "d292fbfb2483529d4d94b128b356613b5a30611f",
            "tests/library_service_tests.cpp": "70f46e407e95983829c6e9ac7f7f0748c02468a6",
            "tests/portals_host_tests.cpp": "9a8c8ffaced93054e34d60f0729db57e5510ab35",
            "tests/comic_palette_contract_tests.py": "b8b8f136fbbaed1b07fdf9c61a8f3da019b145e0",
            ".github/workflows/release.yml": "3a1f7143e36d67085c96a5dec4cfa1aa9fbbf0e9",
            "tests/library_tests.cpp": "aaafa56e012b93b76b9fd793e75aaf3f9ef5b3c8",
            "tests/release_harness_contract_tests.py": "f0dcdc48edc295e1e74d54808367b2db08a7ca24",
            "tests/position_tests.cpp": "7682c11386beaa266bbb5d23b9d97378eb6cf383"
        },
        "evidence": {
            "qualification-evidence/identity.json": "463ed12bef4f69aaf25144aed1e75f70858b9a87e4a24850f3e2c789812ea376",
            "qualification-evidence/gates.json": "cf6210b4f2dae6702f23fc68550f94f18baf86f5d4f5d414678e5a7cec028592",
            "reader-build/Testing/Temporary/LastTest.log": "bd769690334fd866251f039897634f9bda43b9d14e4593d3acecd2f51bc69151",
            "native-graphics-smoke/result.json": "b2f2c6ba8ad707426bb8470a1f3de81c6bae3be9339e455903c8954f813c1e75",
            "ui-settings/summary.json": "3e8a7245af06af1ac2d2dab9aced320c14f17b143afa8be23155c16ca4aec74a",
            "ui-keymaps/summary.json": "4b2908b17ab2418dc93415c2ac8d36cea3228f2ecf60f53216e2d0352e9d88dd",
            "ui-themes/summary.json": "a8b1c00fc7ff3dd0147729cc84fcb726481a254bc355c921eb9f64f74cc0290e",
            "ui-ux/summary.json": "ebb371ac40219cfa30987b00ce533460f04090fb42d87a021e96edc004d3df02",
            "ui-opds/summary.json": "0687ff1fff6feff28a3237a321acd59fb562572939165fe26f97b93f45222309",
            "pdf-smoke/result.json": "4fe9906e131c542ee6a16b464268885c965a3f636627329c1e4b964e533f5fcf",
            "djvu-smoke/result.json": "123def7227660f668739c9c7ed221e787431fa3d2f7607d1bd48a5681930e47d",
            "comic-smoke/result.json": "c368fd06b3208a520ad985daa0cb46abce6119741e369ef1aa82ce37eb08125c",
            "two-page-smoke/summary.json": "a3bff4c93852da48608d8108feb76489b9804a2cf09a2b14e5e565fff94c1b2c",
            "document-heading-smoke/summary.json": "9cba256f15e65502de4052c00948880088608ee86b76cbbe8f598b45ca4d577a",
            "downloaded-books-smoke/summary.json": "2634d5193e9b854e3d20b883a862771ae620fb1d0a4138e36b43ba7d0b5b65ac"
        }
    }
}


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def read_json(path):
    return json.loads(Path(path).read_text(encoding='utf-8-sig'))


def validate_paths(paths):
    require(len(paths) == len(set(paths)) and set(paths) == ALLOWED, 'Unexpected or missing harness path')


def successful_steps(job, names):
    steps = job.get('steps', [])
    for name in names:
        matches = [step for step in steps if step.get('name') == name]
        require(len(matches) == 1 and matches[0].get('conclusion') == 'success', 'Missing successful gate: ' + name)


def native_name(platform, config):
    os_name = 'windows-2022' if platform == 'windows' else 'ubuntu-24.04'
    return f'native ({os_name}, {platform}, {config})'


def validate_run(run, jobs):
    require(isinstance(run, dict) and isinstance(jobs, dict), 'Malformed run/jobs metadata')
    require(run.get('id') == RUN and run.get('run_attempt') == 1, 'Wrong run or attempt')
    require(run.get('repository', {}).get('full_name') == 'ttldtor/reader', 'Wrong repository')
    require(run.get('head_sha') == SOURCE and run.get('event') == 'workflow_dispatch', 'Wrong source harness')
    require(run.get('path') == '.github/workflows/release.yml', 'Wrong workflow')
    require(run.get('status') == 'completed' and run.get('conclusion') == 'failure', 'Wrong run conclusion')
    rows = jobs.get('jobs', [])
    expected = {'validate', 'terminal-pixels', 'draft'} | {native_name(platform, config)
        for platform in ('windows', 'linux') for config in ('Release', 'Debug')}
    require(len(rows) == len(expected) and {row.get('name') for row in rows} == expected, 'Wrong job inventory')
    for job in rows:
        name = job['name']
        require(job.get('status') == 'completed', 'Incomplete original job')
        if name in ('terminal-pixels', 'draft'):
            require(job.get('conclusion') == 'skipped', 'Unexpected downstream outcome')
        elif name == 'validate':
            require(job.get('conclusion') == 'success', 'Original validation failed')
        else:
            require(job.get('conclusion') == 'failure', 'Wrong native job conclusion')
            failures = [step.get('name') for step in job.get('steps', []) if step.get('conclusion') == 'failure']
            require(failures == ['Native Markdown graphics smoke'], 'Unexpected original failure')
            successful_steps(job, ('Apply and identify the admitted test harness', 'CI helper tests',
                'Fetch matching Portals', 'Configure', 'Build', 'Full CTest', 'Preserve raw inputs after build',
                'Retain raw build and packaging inputs', 'UI and paged-reader smoke',
                'Record completed qualification gates', 'Preserve qualification evidence'))
            if ', Release)' in name:
                successful_steps(job, ('Package Release',))


def validate_metadata(metadata):
    require(isinstance(metadata, dict), 'Malformed artifact metadata')
    rows = metadata.get('artifacts', [])
    expected = {name: pin for group in PINS.values() for name, pin in group['artifacts'].items()}
    require(metadata.get('total_count') == len(expected) and len(rows) == len(expected), 'Wrong artifact inventory')
    require({row.get('name') for row in rows} == set(expected), 'Wrong artifact names')
    for row in rows:
        pin = expected[row['name']]
        require(row.get('id') == pin['id'] and row.get('digest') == pin['digest'] and row.get('expired') is False,
                'Wrong artifact identity: ' + row['name'])
        origin = row.get('workflow_run', {})
        require(origin.get('id') == RUN and origin.get('head_sha') == SOURCE, 'Wrong artifact producer')


def validate_graphics_failure(result, platform):
    require(platform in ('windows', 'linux'), 'Unknown graphics platform')
    prefix = ('Timed out waiting for fraction-narrow-ready; screen:' if platform == 'windows' else
              'fraction-narrow-ready: timed out\n')
    require(isinstance(result, dict) and result.get('passed') is False and
            result.get('error', '').startswith(prefix),
            'Unexpected original graphics failure')


def validate_inventory(root, files):
    root = Path(root)
    require(isinstance(files, dict) and files, 'Missing file manifest')
    for name, value in files.items():
        relative = PurePosixPath(name)
        require(not relative.is_absolute() and '..' not in relative.parts and '\\' not in name and ':' not in name,
                'Unsafe manifest path')
        require(isinstance(value, str) and re.fullmatch('[0-9a-f]{64}', value) is not None, 'Malformed file hash')
    actual = {path.relative_to(root).as_posix() for path in root.rglob('*') if path.is_file()} - {'identity.json'}
    require(len({name.casefold() for name in files}) == len(files), 'Manifest case collision')
    # Downloading Linux SDK directories on Windows can coalesce directory case.
    require(len({name.casefold() for name in actual}) == len(actual), 'Input case collision')
    require({name.casefold() for name in actual} == {name.casefold() for name in files}, 'Wrong input inventory')
    for name, expected in files.items():
        require(digest(root / name) == expected, 'Input hash mismatch: ' + name)


def validate_ctest(text):
    entries = re.findall(r'(\d+)/(\d+) Testing: ([^\r\n]+)', text)
    require(len(entries) == 83 and {int(a) for a, _, _ in entries} == set(range(1, 84)) and
            {int(b) for _, b, _ in entries} == {83} and len({name for _, _, name in entries}) == 83,
            'Wrong CTest inventory')
    require(text.count('Test Passed.') == 83 and 'Test Failed.' not in text, 'Failed CTest log')


def validate_artifacts(inputs, evidence, platform, config):
    key = platform + '-' + config
    require(key in PINS, 'Unknown native configuration')
    pin = PINS[key]
    inputs, evidence = Path(inputs), Path(evidence)
    require(digest(inputs / 'identity.json') == pin['identity_sha256'], 'Wrong retained identity hash')
    identity = read_json(inputs / 'identity.json')
    require(identity.get('source_commit') == SOURCE and identity.get('harness_commit') == SOURCE and
            identity.get('platform') == platform and identity.get('configuration') == config,
            'Wrong retained source/configuration')
    require(identity.get('build') == 'success' and identity.get('ctest') == 'success' and
            identity.get('ctest_log_present') is True, 'Unqualified original build')
    validate_inventory(inputs, identity.get('files'))
    for name, expected in pin['evidence'].items():
        require(digest(evidence / name) == expected, 'Evidence hash mismatch: ' + name)
    original = read_json(evidence / 'qualification-evidence/identity.json')
    require(original.get('source_commit') == SOURCE and original.get('harness_commit') == SOURCE,
            'Wrong original qualification identity')
    require(original.get('overlay_blobs') == pin['original_overlay_blobs'], 'Wrong original overlay blobs')
    require(read_json(evidence / 'qualification-evidence/gates.json') ==
            {'build_ctest': 'success', 'ui': 'success', 'native_graphics': 'failure'}, 'Wrong original gates')
    log_path = evidence / 'reader-build/Testing/Temporary/LastTest.log'
    require(digest(log_path) == identity['files']['LastTest.log'], 'CTest logs differ')
    validate_ctest(log_path.read_text(encoding='utf-8-sig'))
    exe = 'build/reader.exe' if platform == 'windows' else 'build/reader'
    exe_hash = identity['files'][exe]
    for name in UI_FILES:
        summary = read_json(evidence / name)
        require(summary.get('passed') is True, 'Failed original UI summary: ' + name)
        if 'executable_sha256' in summary:
            require(summary['executable_sha256'] == exe_hash, 'Wrong original UI executable')
    validate_graphics_failure(read_json(evidence / 'native-graphics-smoke/result.json'), platform)
    return {'source_commit': SOURCE, 'original_harness': SOURCE, 'original_run': RUN,
            'original_run_attempt': 1, 'platform': platform, 'configuration': config,
            'artifacts': pin['artifacts'], 'reader_sha256': exe_hash,
            'retained_files': identity['files'], 'original_ctest_passed': 83,
            'original_ui_suites_passed': len(UI_FILES)}


def validate_package(directory, platform, executable_sha256):
    require(platform in ('windows', 'linux'), 'Unknown package platform')
    pin = PINS[platform + '-Release']['package']
    directory = Path(directory)
    require({path.name for path in directory.iterdir()} == set(pin['files']), 'Wrong package inventory')
    for name, expected in pin['files'].items():
        require(digest(directory / name) == expected, 'Package hash mismatch: ' + name)
    archive = directory / pin['archive']
    suffix = '/reader.exe' if platform == 'windows' else '/reader'
    if platform == 'windows':
        with zipfile.ZipFile(archive) as package:
            members = [name for name in package.namelist() if name.endswith(suffix)]
            require(len(members) == 1, 'Wrong packaged executable inventory')
            content = package.read(members[0])
    else:
        with tarfile.open(archive, 'r:gz') as package:
            members = [member for member in package.getmembers() if member.name.endswith(suffix)]
            require(len(members) == 1 and members[0].isfile(), 'Wrong packaged executable inventory')
            content = package.extractfile(members[0]).read()
    require(hashlib.sha256(content).hexdigest() == executable_sha256, 'Wrong packaged executable')
    return pin
