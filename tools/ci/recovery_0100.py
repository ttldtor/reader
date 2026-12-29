# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Reader 0.10.0 Linux Debug recovery policy, imported by its workflow.

Inputs are GitHub run API and gh run view job JSON, changed paths, and generated
Ninja files. Returns bounded receipts or raises ValueError for invalid evidence.
The workflow supplies the inputs; this module has no standalone CLI or writes.
"""
import re

SOURCE_COMMIT = 'e407c9d0f251e99aae0108e3d79f32f988cac596'
TAG = 'v0.10.0'
PRODUCER_RUN = 52554326291
PRODUCER_HARNESS = SOURCE_COMMIT
FAILED_JOB = 162604736879
DEBUG_PROFILE = 'native (ubuntu-24.04, linux, Debug)'
OTHER_PROFILES = (
    'native (ubuntu-24.04, linux, Release)',
    'native (windows-2022, windows, Release)',
    'native (windows-2022, windows, Debug)',
)
ALLOWED_HARNESS_PATHS = frozenset((
    '.github/workflows/release.yml', '.github/workflows/release-0100-debug-recovery.yml',
    'tools/ci/recovery_0100.py', 'tools/ci/test_recovery_0100.py',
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
        required = set(OTHER_PROFILES) | {DEBUG_PROFILE, 'validate'}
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
