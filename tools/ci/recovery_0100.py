# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Reader 0.10.0 Debug recovery and retained-qualification policy, imported by its workflow.

Inputs are GitHub run API and gh run view job JSON, changed paths, generated
Ninja files, and retained identity, CTest log and UI summaries. Returns bounded receipts or raises ValueError for invalid evidence.
The workflow supplies the inputs; this module has no standalone CLI or writes.
"""
import re

SOURCE_COMMIT = 'e407c9d0f251e99aae0108e3d79f32f988cac596'
TAG = 'v0.10.0'
PRODUCER_RUN = 52554326291
PRODUCER_HARNESS = SOURCE_COMMIT
FAILED_JOB = 162604736879
DEBUG_PROFILE = 'native (ubuntu-24.04, linux, Debug)'
WINDOWS_DEBUG_PROFILE = 'native (windows-2022, windows, Debug)'
WINDOWS_FAILED_JOB = 162604736859
OTHER_PROFILES = (
    'native (ubuntu-24.04, linux, Release)',
    'native (windows-2022, windows, Release)',
)
ALLOWED_HARNESS_PATHS = frozenset((
    '.github/workflows/release.yml', '.github/workflows/release-0100-debug-recovery.yml',
    'tools/ci/recovery_0100.py', 'tools/ci/test_recovery_0100.py',
    'tests/settings_panel_smoke.py',
    'docs/releasing.md', 'docs/releasing.ru.md', 'docs/developers.md', 'docs/developers.ru.md',
))
REQUIRED_HARNESS_PATHS = frozenset((
    '.github/workflows/release-0100-debug-recovery.yml',
    'tools/ci/recovery_0100.py', 'tools/ci/test_recovery_0100.py',
))
POOL = 'reader_release_link'
TARGETS = ('reader', 'reader_pdf_tests', 'reader_portals_host_tests')


def require(condition, message):
    if not condition:
        raise ValueError(message)


def validate_harness_paths(paths):
    """Admit only the reviewed harness delta and require its recovery files."""
    try:
        unique = set(paths)
        require(len(unique) == len(paths), 'Duplicate harness path')
        require(REQUIRED_HARNESS_PATHS <= unique <= ALLOWED_HARNESS_PATHS,
                'Unexpected or missing harness path')
    except (TypeError, AttributeError) as error:
        raise ValueError('Malformed harness paths') from error


def validate_producer(run_api_json, jobs_ghview_json, require_complete=False):
    """Validate the failed producer, optionally requiring all remaining gates final."""
    try:
        run, jobs = run_api_json, jobs_ghview_json
        require(run.get('id') == PRODUCER_RUN and run.get('run_attempt') == 1, 'Wrong producer attempt')
        require(run.get('repository', {}).get('full_name') == 'ttldtor/reader', 'Wrong repository')
        require(run.get('head_sha') == PRODUCER_HARNESS == SOURCE_COMMIT, 'Wrong source or harness')
        require(run.get('event') == 'workflow_dispatch' and run.get('path') == '.github/workflows/release.yml',
                'Wrong producer workflow')
        if require_complete:
            require(run.get('status') == 'completed' and run.get('conclusion') == 'failure',
                    'Original producer must remain failed')
        else:
            require((run.get('status'), run.get('conclusion')) in
                    {('in_progress', None), ('completed', 'failure')}, 'Unexpected producer state')
        require(jobs.get('headSha') == PRODUCER_HARNESS, 'Wrong jobs head SHA')
        rows = jobs['jobs']
        require(isinstance(rows, list), 'Malformed jobs')
        by_name = {row['name']: row for row in rows}
        require(len(by_name) == len(rows), 'Duplicate job name')
        required = set(OTHER_PROFILES) | {DEBUG_PROFILE, WINDOWS_DEBUG_PROFILE, 'validate'}
        expected = required | {'terminal-pixels', 'draft'}
        require(required <= set(by_name) <= expected, 'Unexpected or missing producer jobs')
        if require_complete:
            require(set(by_name) == expected, 'Missing downstream jobs')
        validate = by_name['validate']
        require((validate.get('status'), validate.get('conclusion')) == ('completed', 'success'),
                'Validation did not pass')
        debug = by_name[DEBUG_PROFILE]
        require(debug.get('databaseId') == FAILED_JOB and
                (debug.get('status'), debug.get('conclusion')) == ('completed', 'failure'),
                'Wrong failed Debug job')
        steps = debug['steps']
        for name, conclusion in (('Configure', 'success'), ('Build', 'failure')):
            matches = [step for step in steps if step.get('name') == name]
            require(len(matches) == 1 and matches[0].get('status') == 'completed' and
                    matches[0].get('conclusion') == conclusion, 'Wrong Debug step: ' + name)
        windows = by_name[WINDOWS_DEBUG_PROFILE]
        require(windows.get('databaseId') == WINDOWS_FAILED_JOB and
                (windows.get('status'), windows.get('conclusion')) == ('completed', 'failure'),
                'Wrong failed Windows Debug job')
        for name, conclusion in (('Build', 'success'), ('Full CTest', 'success'),
                                 ('UI and paged-reader smoke', 'failure'),
                                 ('Native Markdown graphics smoke', 'skipped')):
            matches = [step for step in windows['steps'] if step.get('name') == name]
            require(len(matches) == 1 and matches[0].get('status') == 'completed' and
                    matches[0].get('conclusion') == conclusion, 'Wrong Windows Debug step: ' + name)
        for name in OTHER_PROFILES:
            job = by_name[name]
            state = (job.get('status'), job.get('conclusion'))
            allowed = {('completed', 'success')}
            if not require_complete:
                allowed |= {('in_progress', ''), ('in_progress', None), ('queued', ''), ('queued', None)}
            require(state in allowed, 'Unexpected profile state: ' + name)
        for name in ('terminal-pixels', 'draft'):
            if name in by_name:
                state = (by_name[name].get('status'), by_name[name].get('conclusion'))
                allowed = {('completed', 'skipped')}
                if not require_complete:
                    allowed |= {('queued', ''), ('queued', None), ('pending', ''), ('pending', None)}
                require(state in allowed, 'Unexpected downstream state: ' + name)
        return {'producer_run': PRODUCER_RUN, 'source_commit': SOURCE_COMMIT, 'tag': TAG,
                'producer_harness': PRODUCER_HARNESS, 'failed_job': FAILED_JOB,
                'windows_failed_job': WINDOWS_FAILED_JOB,
                'producer_status': run['status'], 'producer_conclusion': run.get('conclusion'),
                'complete': require_complete}
    except (KeyError, TypeError, AttributeError, IndexError) as error:
        raise ValueError('Malformed producer evidence') from error


def _blocks(text):
    """Yield Ninja top-level statements and their indented bindings."""
    require(isinstance(text, str), 'Malformed Ninja input')
    statement = None
    bindings = []
    for line in text.splitlines():
        if line.startswith((' ', '\t')):
            if statement is not None:
                bindings.append(line.strip())
        elif line and not line.startswith('#'):
            if statement is not None:
                yield statement, bindings
            statement, bindings = line, []
    if statement is not None:
        yield statement, bindings


def verify_link_pool(build_ninja_text, rules_ninja_text):
    """Require the pool declaration and one actual pooled executable edge per target."""
    blocks = list(_blocks(build_ninja_text)) + list(_blocks(rules_ninja_text))
    pools = [bindings for statement, bindings in blocks if statement.strip() == 'pool ' + POOL]
    require(len(pools) == 1, 'Missing or duplicate link pool')
    depths = [line.split('=', 1)[1].strip() for line in pools[0] if re.match(r'^depth\s*=', line)]
    require(depths == ['1'], 'Wrong link pool depth')
    found = {target: 0 for target in TARGETS}
    for statement, bindings in blocks:
        match = re.match(r'^build\s+(.+?)\s*:\s*(\S+)(?:\s|$)', statement)
        if not match:
            continue
        outputs, rule = match.groups()
        for target in TARGETS:
            if target not in outputs.split('|', 1)[0].split():
                continue
            if not rule.startswith('CXX_EXECUTABLE_LINKER__' + target + '_'):
                continue
            found[target] += 1
            pools_used = [line.split('=', 1)[1].strip() for line in bindings if re.match(r'^pool\s*=', line)]
            require(pools_used == [POOL], 'Wrong pool for target: ' + target)
    require(all(count == 1 for count in found.values()), 'Missing or duplicate executable link edge')
    return {'pool': POOL, 'depth': 1, 'targets': list(TARGETS)}


RETAINED_UI = ('settings', 'keymaps', 'themes', 'ux', 'opds', 'pdf', 'djvu', 'comic',
               'document-heading', 'downloaded-books')


def validate_windows_retained(identity_json, last_test_log, ui_summaries):
    """Validate producer snapshot metadata, complete CTest log and ten prior UI results.

    Caller must independently verify every retained file against the snapshot hashes.
    """
    try:
        identity = identity_json
        require(identity.get('source_commit') == SOURCE_COMMIT and
                identity.get('harness_commit') == PRODUCER_HARNESS, 'Wrong retained identity')
        require(identity.get('platform') == 'windows' and identity.get('configuration') == 'Debug' and
                identity.get('build') == 'success' and identity.get('ctest') == 'success' and
                identity.get('ctest_log_present') is True, 'Wrong retained build state')
        files = identity['files']
        for path in ('build/reader.exe', 'build/pdfium.dll', 'LastTest.log'):
            require(isinstance(files.get(path), str) and re.fullmatch(r'[0-9a-f]{64}', files[path]),
                    'Missing or invalid retained hash: ' + path)
        exe_sha = files['build/reader.exe']
        headers = list(re.finditer(r'(?m)^(\d+)/(\d+) Test: ([^\r\n]+)\r?$', last_test_log))
        require(len(headers) == 87 and {int(m[1]) for m in headers} == set(range(1, 88)) and
                all(int(m[2]) == 87 for m in headers) and
                len({m[3] for m in headers}) == 87, 'Incomplete retained CTest log')
        for index, header in enumerate(headers):
            section = last_test_log[header.end():headers[index + 1].start() if index + 1 < len(headers) else len(last_test_log)]
            pieces = section.split('<end of output>', 1)
            require(len(pieces) == 2 and re.findall(r'(?m)^Test (Passed|Failed)\.\r?$', pieces[1]) == ['Passed'],
                    'Incomplete or failed retained test: ' + header[3])
        require(isinstance(ui_summaries, dict) and set(ui_summaries) == set(RETAINED_UI),
                'Wrong retained UI inventory')
        for name in RETAINED_UI:
            summary = ui_summaries[name]
            require(summary.get('passed') is True, 'Retained UI did not pass: ' + name)
            if name in ('document-heading', 'downloaded-books') or 'executable_sha256' in summary:
                require(summary.get('executable_sha256') == exe_sha, 'Wrong UI executable: ' + name)
        return {'retained_ctest': 87, 'retained_ui': list(RETAINED_UI), 'executable_sha256': exe_sha,
                'missing': ['two-page', 'native-graphics']}
    except (KeyError, TypeError, AttributeError, IndexError) as error:
        raise ValueError('Malformed retained Windows evidence') from error
