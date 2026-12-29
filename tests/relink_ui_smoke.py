# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Exercise explicit file relinking in hidden Reader terminal sessions.

Run: python tests/relink_ui_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR

Uses original FB2 fixture files and an owned loopback OPDS server; no public
catalogues, user books or user state are accessed. Tests 48/32-column dark and
light profiles, ordinary local library and actual downloaded acquisition. Most
fixtures move between processes; a separate scenario moves the active owned file. Captures VT,
terminal cell/color JSON, input traces and a summary in a new directory.
Cell snapshots are reconstructed from terminal output, not physical screenshots.
Requires Python 3 and an existing Reader binary; no build or network installation.
--conpty-dll optionally supplies an existing Windows ConPTY runtime.
Exit: 0 pass/help, 1 assertion/runtime/I/O failure, 2 invalid arguments.
--help creates nothing and starts no Reader or listener.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import sqlite3
import sys
import traceback
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True

import opds_acquisition_smoke as acquisition
from markdown_source_smoke import activate
from native_smoke import reading_mark, require
from reader_ui_smoke import Session, clickCaption, replaceDialogPath, waitSettled

ENTER = b'\r'
PAGE_DOWN = b'\x1b[6~'


def book_bytes():
    paragraphs = ''.join(
        f'<p>ORIGINAL PARAGRAPH {i:03d}: this saved location survives a moved book.</p>'
        for i in range(100)
    )
    return ('<?xml version="1.0" encoding="UTF-8"?>'
            '<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">'
            '<description><title-info><author><last-name>Fixture Author</last-name></author>'
            '<book-title>Relink Fixture Book</book-title></title-info></description>'
            '<body><section><title><p>Fixture chapter</p></title>' + paragraphs +
            '</section></body></FictionBook>').encode('utf-8')


def database_rows(state):
    uri = (state / 'library.sqlite').resolve().as_uri() + '?mode=ro'
    with sqlite3.connect(uri, uri=True) as db:
        return {
            'publications': db.execute('SELECT id FROM publications ORDER BY id').fetchall(),
            'locations': db.execute('SELECT publication, path FROM local_locations ORDER BY publication, path').fetchall(),
            'acquisitions': db.execute('SELECT * FROM opds_acquisitions ORDER BY publication').fetchall(),
        }


def settled_mark(session, label):
    text = waitSettled(session, lambda t: reading_mark(t) is not None and 'ORIGINAL PARAGRAPH' in t, label)
    return reading_mark(text)


def save_position(session):
    initial = settled_mark(session, '01-book-open')
    session.send(PAGE_DOWN * 3)
    text = waitSettled(session, lambda t: reading_mark(t) is not None and reading_mark(t)[0] > initial[0],
                       '02-position-before-move')
    return reading_mark(text)


def assert_relinked(before, after, old, new, downloaded):
    require(before['publications'] == after['publications'], 'Relink changed publication IDs or created duplicates')
    require(before['acquisitions'] == after['acquisitions'], 'Relink changed OPDS acquisition provenance')
    require(len(before['locations']) == len(after['locations']) == 1, 'Expected one indexed location')
    require(Path(before['locations'][0][1]) == old.resolve(), 'Unexpected original location')
    require(after['locations'][0][0] == before['locations'][0][0] and
            Path(after['locations'][0][1]) == new.resolve(), 'Relink did not preserve publication and change path')
    require(bool(after['acquisitions']) == downloaded, 'Incorrect OPDS fixture provenance')


def find_file(session, new_path, label):
    clickCaption(session, 'Find file')
    waitSettled(session, lambda t: '[ Open book ]' in t and 'Path' in t, label + '-chooser')
    replaceDialogPath(session, new_path)
    session.send(ENTER)
    waitSettled(session, lambda t: '[ Open book ]' not in t,
                label + '-selected')


def resize_roundtrip(session, initial_width, label):
    other = 32 if initial_width == 48 else 48
    for width in (other, initial_width):
        offset = len(session.child.raw)
        session.resize(width, 20)
        waitSettled(session, lambda _: session.observe().columns == width and
                    b'\x1b[?2026l' in bytes(session.child.raw[offset:]), f'{label}-{width}')

def assert_position(session, expected):
    observed = settled_mark(session, '07-restored-reading')
    require(observed == expected, f'Position changed after relink: before={expected}, after={observed}')


def legacy_name(path):
    value = 14695981039346656037
    for byte in path.encode('utf-8'):
        value = ((value ^ byte) * 1099511628211) & ((1 << 64) - 1)
    return f'{value:016x}.xml'


def conflicting_legacy_profile(args, out, state, root, old, new):
    managed = []
    for path in state.rglob('*.xml'):
        try:
            element = ET.parse(path).getroot()
        except ET.ParseError:
            continue
        if element.tag == 'position' and element.get('source', '').startswith('library:'):
            managed.append((path, element))
    require(len(managed) == 1, 'Expected one owned managed position fixture')
    stable_path, stable = managed[0]
    fixtures = []
    for path, extra in ((old, 0), (new, 1)):
        # Both are valid legacy records for the same file version; only the mark differs.
        node = ET.fromstring(ET.tostring(stable))
        key = path.resolve().as_posix()
        node.set('source', key)
        node.set('block', str(int(node.get('block')) + extra))
        target = stable_path.parent / legacy_name(key)
        ET.ElementTree(node).write(target, encoding='utf-8', xml_declaration=True)
        fixtures.append((target, target.read_bytes()))
    stable_path.unlink()
    with Session(args, out, 'legacy-conflict', None, columns=48, rows=20, theme='dark', state=state,
                 extra_args=['--library-root', root]) as session:
        waitSettled(session, lambda t: 'Relink Fixture' in t and 'Ready' in t, '01-library')
        session.send(ENTER)
        waitSettled(session, lambda t: 'Conflicting legacy reading positions' in t, '02-conflict-visible')
        checks = list(session.checks)
    require(not stable_path.exists(), 'A failed migration wrote a managed position')
    require(all(path.read_bytes() == data for path, data in fixtures), 'A failed migration changed legacy state')
    return {'name': 'legacy-conflict', 'checks': checks, 'legacy_states_unchanged': True}

def local_profile(args, out, theme, width):
    name = f'local-{theme}-{width}'
    root = out / (name + '-root')
    root.mkdir()
    outside = out / (name + '-outside')
    outside.mkdir()
    old = root / 'original.fb2'
    new = outside / 'renamed.fb2'
    state = out / (name + '-state')
    old.write_bytes(book_bytes())
    with Session(args, out, name + '-before', None, columns=width, rows=20, theme=theme, state=state,
                 extra_args=['--library-root', root]) as session:
        waitSettled(session, lambda t: 'Relink Fixture' in t and 'Ready' in t, '00-library-indexed')
        session.send(ENTER)
        position = save_position(session)
    before = database_rows(state)
    old.rename(new)
    with Session(args, out, name + '-after', None, columns=width, rows=20, theme=theme, state=state,
                 extra_args=['--library-root', root]) as session:
        waitSettled(session, lambda t: 'Relink Fixture' in t and 'Ready' in t and '[missing]' in t,
                    '03-missing-library-book')
        resize_roundtrip(session, width, '03-library-resize')
        if theme == 'dark' and width == 48:
            mismatch = outside / 'different.fb2'
            mismatch.write_bytes(b'<FictionBook/>')
            find_file(session, mismatch, '04-mismatch')
            waitSettled(session, lambda t: 'Selected file' in t and '[missing]' in t, '05-mismatch-rejected')
            require(database_rows(state) == before, 'Rejected file changed the catalogue')
        find_file(session, new, '06-match')
        waitSettled(session, lambda t: 'Relink Fixture' in t and '[missing]' not in t and 'File linked' in t,
                    '06-library-relinked')
        session.send(ENTER)
        assert_position(session, position)
        checks = list(session.checks)
    after = database_rows(state)
    assert_relinked(before, after, old, new, False)
    if theme == 'dark' and width == 48:
        conflict = conflicting_legacy_profile(args, out, state, root, old, new)
    else:
        conflict = None
    return {'conflict': conflict, 'name': name, 'position': position, 'checks': checks, 'database': 'stable publication and new path'}


def active_profile(args, out):
    name = 'active-dark-48'
    root = out / (name + '-root')
    root.mkdir()
    outside = out / (name + '-outside')
    outside.mkdir()
    old, new = root / 'active.fb2', outside / 'renamed.fb2'
    state = out / (name + '-state')
    old.write_bytes(book_bytes())
    with Session(args, out, name, None, columns=48, rows=20, theme='dark', state=state,
                 extra_args=['--library-root', root]) as session:
        waitSettled(session, lambda t: 'Relink Fixture' in t and 'Ready' in t, '00-library-indexed')
        session.send(ENTER)
        position = save_position(session)
        before = database_rows(state)
        try:
            old.rename(new)
        except OSError as error:
            raise AssertionError(f'Could not externally move the active fixture file: {error}') from error
        session.send(b'\x1bOP')
        waitSettled(session, lambda t: 'Relink Fixture' in t and 'Library' in t, '03-return-to-library')
        find_file(session, new, '04-active-relink')
        waitSettled(session, lambda t: 'File linked' in t, '05-active-linked')
        session.send(ENTER)
        assert_position(session, position)
        checks = list(session.checks)
    assert_relinked(before, database_rows(state), old, new, False)
    return {'name': name, 'position': position, 'checks': checks, 'active_external_move': 'verified'}

def downloaded_profile(args, out, theme, width):
    name = f'download-{theme}-{width}'
    state = out / (name + '-state')
    downloads = out / (name + '-downloads')
    outside = out / (name + '-outside')
    outside.mkdir()
    new = outside / 'renamed.fb2'
    acquisition.book_bytes = book_bytes
    with acquisition.Catalogue() as server:
        with Session(args, out, name + '-before', None, columns=width, rows=20, theme=theme, state=state,
                     extra_args=['--opds', server.url, '--download-dir', downloads]) as session:
            waitSettled(session, lambda t: acquisition.TITLE in t and 'OPDS 1/' in t, '00-provider')
            session.send(ENTER)
            waitSettled(session, lambda t: 'Download FB2' in t, '00-format')
            session.send(ENTER)
            position = save_position(session)
        files = list(downloads.glob('*.fb2'))
        require(len(files) == 1 and server.book_requests() == 1, 'Expected one original acquisition')
        old = files[0]
        before = database_rows(state)
        old.rename(new)
        requests = len(server.requests)
        server.reject_book = True
        with Session(args, out, name + '-after', None, columns=width, rows=20, theme=theme, state=state,
                     extra_args=['--library']) as session:
            activate(session, 'Downloads', '03-open-downloads-menu')
            waitSettled(session, lambda t: 'Downloaded books' in t and 'Ready' in t and '[missing]' in t,
                        '03-missing-downloaded-book')
            resize_roundtrip(session, width, '03-download-resize')
            find_file(session, new, '04-match')
            waitSettled(session, lambda t: 'Downloaded books' in t and '[missing]' not in t and 'File linked' in t,
                        '06-download-relinked')
            clickCaption(session, '[ Open ]')
            assert_position(session, position)
            checks = list(session.checks)
        after = database_rows(state)
        assert_relinked(before, after, old, new, True)
        require(len(server.requests) == requests, 'Relinking or opening made an unexpected network request')
        return {'name': name, 'position': position, 'checks': checks, 'network_requests': 0,
                'database': 'stable publication, new path and unchanged acquisition provenance'}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True, type=Path, help='Existing Reader executable; never builds.')
    parser.add_argument('--evidence-dir', required=True, type=Path, help='New fixture/evidence directory; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing modern Windows ConPTY runtime; default system runtime.')
    parser.add_argument('--theme', choices=['dark', 'light', 'all'], default='all', help='Default both themes.')
    parser.add_argument('--columns', choices=[32, 48], type=int, help='Default both narrow widths.')
    parser.add_argument('--scope', choices=['local', 'downloads', 'all'], default='all', help='Default both library paths.')
    names = [f'{scope}-{theme}-{width}' for scope in ('local', 'download')
             for theme in ('dark', 'light') for width in (48, 32)] + ['active-dark-48']
    parser.add_argument('--skip-profile', action='append', default=[], choices=names,
                        help='Skip a previously verified profile; repeatable, no previous evidence is modified.')
    args = parser.parse_args()
    out = args.evidence_dir.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result = {'passed': False, 'physical_pixels_verified': False, 'profiles': [],
              'executable_sha256': hashlib.sha256(args.exe.read_bytes()).hexdigest()}
    try:
        for theme in (['dark', 'light'] if args.theme == 'all' else [args.theme]):
            for width in ([48, 32] if args.columns is None else [args.columns]):
                if args.scope in ('all', 'local') and f'local-{theme}-{width}' not in args.skip_profile:
                    result['profiles'].append(local_profile(args, out, theme, width))
                if args.scope in ('all', 'downloads') and f'download-{theme}-{width}' not in args.skip_profile:
                    result['profiles'].append(downloaded_profile(args, out, theme, width))
        if (args.scope in ('all', 'local') and args.theme in ('all', 'dark') and args.columns in (None, 48)
                and 'active-dark-48' not in args.skip_profile):
            result['profiles'].append(active_profile(args, out))
        require(result['profiles'], 'No unchecked profiles selected')
        result['passed'] = True
        print(f'Passed {len(result["profiles"])} terminal relink profiles.')
        return 0
    except Exception as error:
        result['error'] = f'{type(error).__name__}: {error}'
        traceback.print_exc()
        return 1
    finally:
        (out / 'summary.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    raise SystemExit(main())
