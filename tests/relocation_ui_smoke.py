# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Verify Reader book rename and same-volume move using isolated fixtures.

Run: python tests/relocation_ui_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR
Creates original FB2 files, temporary catalogue and a loopback OPDS server; never
accesses user books, state or public catalogues. Checks local and downloaded books
in dark/light themes at 32/48 columns, active position, rename, move, cancellation,
occupied destination, unchanged catalogue identity and OPDS acquisition. Records
actual terminal VT, input trace and text/color frames under a new output directory.
Snapshots are terminal-cell reconstructions, not physical screenshots or FPS.
Requires Python 3 and an existing Reader; no builds or dependency installation.
--conpty-dll chooses an existing Windows runtime. --skip-profile retains evidence
from separately completed profiles on the same executable. Own children and the
loopback server are closed on exit. Exit 0 success/help, 1 check/I/O error, 2 bad
arguments. --help requires no inputs, creates nothing and starts no process.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
from pathlib import Path
import sys
import traceback
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True

import opds_acquisition_smoke as acquisition
from markdown_source_smoke import TOGGLE, activate
from native_smoke import reading_mark, require
from reader_ui_smoke import Session, clickCaption, clickDialogControl, replaceDialogPath, waitSettled
from relink_ui_smoke import book_bytes, database_rows, save_position, settled_mark, resize_roundtrip

ENTER = b'\r'
ESCAPE = b'\x1b'
F1 = b'\x1bOP'
PAGE_DOWN = b'\x1b[6~'


def wait_book_list(session, label, downloaded):
    header = 'Downloaded books' if downloaded else 'Library'
    return waitSettled(session, lambda t: header in t and 'Find file' in t and
                       ('Provider Named Book' in t if downloaded else 'Relink Fixture' in t), label)


def position_matches(session, expected, label):
    observed = settled_mark(session, label)
    require(observed == expected, f'Reading position changed: before={expected}, after={observed}')


def assert_identity(before, after, target, downloaded):
    require(before['publications'] == after['publications'], 'Publication IDs changed')
    require(before['acquisitions'] == after['acquisitions'], 'Acquisition provenance changed')
    require(len(before['locations']) == len(after['locations']) == 1, 'Expected one registered location')
    require(after['locations'][0][0] == before['locations'][0][0], 'Location belongs to another publication')
    require(Path(after['locations'][0][1]) == target.resolve(), 'Catalogue location did not follow the file')
    require(bool(after['acquisitions']) == downloaded, 'Unexpected downloaded-book provenance')


def fill_name(session, name):
    # Focus the field inside the modal, not a similar caption behind it.
    rows = session.text().splitlines()
    start = next(index for index, row in enumerate(rows) if 'Rename book' in row)
    caption = next(index for index in range(start + 1, len(rows)) if 'Name' in rows[index])
    column = rows[caption].index('Name') + 2
    session.send(f'\x1b[<0;{column + 1};{caption + 2}M\x1b[<0;{column + 1};{caption + 2}m'.encode())
    session.send(b'\x01' + b'\x1b[3~' * 512 + name.encode('utf-8'))


def rename_dialog(session, label):
    clickCaption(session, 'Rename')
    waitSettled(session, lambda t: 'Rename book' in t and 'Name' in t, label)


def rename_to(session, name, label):
    rename_dialog(session, label + '-dialog')
    fill_name(session, name)
    waitSettled(session, lambda t: 'Rename book' in t and name in t, label + '-name')
    # The list behind the modal can contain an identically named button.
    rows = session.text().splitlines()
    start = next(index for index, row in enumerate(rows) if 'Rename book' in row)
    line = next(index for index in range(start + 1, len(rows)) if '[ Rename ]' in rows[index])
    column = rows[line].index('[ Rename ]') + len('[ Rename ]') // 2
    session.send(f'\x1b[<0;{column + 1};{line + 1}M\x1b[<0;{column + 1};{line + 1}m'.encode())


def move_to(session, destination, label):
    clickCaption(session, 'Move')
    waitSettled(session, lambda t: 'Select directory' in t and 'Path' in t, label + '-dialog')
    replaceDialogPath(session, destination)
    session.send(ENTER)
    waitSettled(session, lambda t: 'Select directory' in t and 'fixture-marker-dir' in t and 'Current folder' in t,
                label + '-destination')
    clickDialogControl(session, 'Current folder')
    waitSettled(session, lambda t: 'Select directory' not in t, label + '-selected')


def wait_result(session, path, state, label):
    # Worker commits both filesystem and catalogue before success can be observed.
    notice = 'Book renamed.' if label.endswith('-renamed') else 'Book moved.'
    waitSettled(session, lambda t: (notice in t or ('markdown' in label and '[Source]' in t)) and
                path.is_file() and len(database_rows(state)['locations']) == 1 and
                Path(database_rows(state)['locations'][0][1]) == path.resolve() and 'Rename book' not in t and
                'Select directory' not in t, label)


def clear_reading_notice(session, label):
    # Library Escape navigates; clear a notification only when the reader is active.
    text = session.text()
    reading = '[Source]' in text or ('ORIGINAL PARAGRAPH' in text and 'Find file' not in text)
    if reading and ('Book renamed.' in text or 'Book moved.' in text):
        session.send(ESCAPE)
        waitSettled(session, lambda t: 'Book renamed.' not in t and 'Book moved.' not in t, label)


def run_actions(session, state, old, destination, position, downloaded, label):
    before = database_rows(state)
    before_bytes = old.read_bytes()
    require(len(before['locations']) == 1 and Path(before['locations'][0][1]) == old.resolve(),
            'Unexpected selected starting location')
    wait_book_list(session, label + '-list', downloaded)
    resize_roundtrip(session, session.observe().columns, label + '-resize')
    rename_dialog(session, label + '-cancel-dialog')
    fill_name(session, 'cancelled.fb2')
    if label == '02-local' and session.observe().columns == 48:
        for width in (32, 48):
            session.resize(width, 20)
            waitSettled(session, lambda t: session.observe().columns == width and 'Rename book' in t and
                        'cancelled.fb2' in t, label + f'-rename-dialog-resize-{width}')
    session.send(ESCAPE)
    wait_book_list(session, label + '-cancelled', downloaded)
    require(database_rows(state) == before and old.read_bytes() == before_bytes and
            not (old.parent / 'cancelled.fb2').exists(), 'Cancelled rename changed a book or catalogue')

    occupied = old.parent / 'occupied.fb2'
    sentinel = b'owned fixture - do not overwrite\n'
    occupied.write_bytes(sentinel)
    rename_to(session, occupied.name, label + '-occupied')
    waitSettled(session, lambda t: 'Rename book' in t and 'Library: Destination' in t,
                label + '-occupied-rejected')
    require(occupied.read_bytes() == sentinel and old.read_bytes() == before_bytes and database_rows(state) == before,
            'Occupied destination changed either file or catalogue')
    session.send(ESCAPE)
    wait_book_list(session, label + '-after-conflict', downloaded)

    renamed = old.parent / 'renamed.fb2'
    rename_to(session, renamed.name, label + '-rename')
    wait_result(session, renamed, state, label + '-renamed')
    clear_reading_notice(session, label + '-rename-notice-cleared')
    require(not old.exists() and renamed.read_bytes() == before_bytes and occupied.read_bytes() == sentinel,
            'Rename changed contents or affected unrelated file')
    assert_identity(before, database_rows(state), renamed, downloaded)
    if 'ORIGINAL PARAGRAPH' in session.text() and 'Library' not in session.text():
        position_matches(session, position, label + '-rename-active-position')
        if downloaded:
            activate(session, 'Downloads', label + '-return-downloads')
        else:
            session.send(F1)
        wait_book_list(session, label + '-return-list', downloaded)
    move_to(session, destination, label + '-move')
    moved = destination / renamed.name
    wait_result(session, moved, state, label + '-moved')
    clear_reading_notice(session, label + '-move-notice-cleared')
    require(not renamed.exists() and moved.read_bytes() == before_bytes and occupied.read_bytes() == sentinel,
            'Move changed contents or affected unrelated file')
    assert_identity(before, database_rows(state), moved, downloaded)
    if 'ORIGINAL PARAGRAPH' not in session.text() or 'Library' in session.text():
        if downloaded:
            clickCaption(session, '[ Open ]')
        else:
            session.send(ENTER)
    position_matches(session, position, label + '-restored')
    return moved


def local_profile(args, out, theme, width):
    name = f'local-{theme}-{width}'
    root = out / (name + '-root')
    root.mkdir()
    destination = out / (name + '-destination')
    destination.mkdir()
    (destination / 'fixture-marker-dir').mkdir()
    old = root / 'original.fb2'
    state = out / (name + '-state')
    old.write_bytes(book_bytes())
    with Session(args, out, name, None, columns=width, rows=20, theme=theme, state=state,
                 extra_args=['--library-root', root]) as session:
        wait_book_list(session, '01-library', False)
        session.send(ENTER)
        position = save_position(session)
        session.send(F1)
        if theme == 'dark' and width == 48:
            wait_book_list(session, '01-before-card', False)
            before_card = database_rows(state)
            clickCaption(session, 'Details')
            waitSettled(session, lambda t: 'Back to list' in t and 'Rename' in t, '01-card')
            rename_dialog(session, '01-card-rename')
            fill_name(session, 'cancelled-card.fb2')
            session.send(ESCAPE)
            waitSettled(session, lambda t: 'Rename book' not in t and 'Back to list' in t,
                        '01-card-cancelled')
            require(database_rows(state) == before_card and not (root / 'cancelled-card.fb2').exists(),
                    'Card cancellation changed the catalogue or created a file')
            clickCaption(session, 'Back to list')
        moved = run_actions(session, state, old, destination, position, False, '02-local')
        checks = list(session.checks)
    with Session(args, out, name + '-restart', None, columns=width, rows=20, theme=theme, state=state,
                 extra_args=['--library']) as session:
        wait_book_list(session, '03-library-after-restart', False)
        session.send(ENTER)
        position_matches(session, position, '04-restart-position')
        restart_checks = list(session.checks)
    return {'name': name, 'position': position, 'new_path': str(moved), 'checks': checks,
            'restart_checks': restart_checks, 'active_book': True, 'cancel_and_collision': True}


def downloaded_profile(args, out, theme, width):
    name = f'download-{theme}-{width}'
    state = out / (name + '-state')
    downloads = out / (name + '-downloads')
    destination = out / (name + '-destination')
    destination.mkdir()
    (destination / 'fixture-marker-dir').mkdir()
    acquisition.book_bytes = book_bytes
    with acquisition.Catalogue() as server:
        with Session(args, out, name, None, columns=width, rows=20, theme=theme, state=state,
                     extra_args=['--opds', server.url, '--download-dir', downloads]) as session:
            waitSettled(session, lambda t: acquisition.TITLE in t and 'OPDS 1/' in t, '00-provider')
            session.send(ENTER)
            waitSettled(session, lambda t: 'Download FB2' in t, '00-format')
            session.send(ENTER)
            position = save_position(session)
            originals = list(downloads.glob('*.fb2'))
            require(len(originals) == 1 and server.book_requests() == 1, 'Expected one initial download')
            before_requests = len(server.requests)
            server.reject_book = True
            activate(session, 'Downloads', '01-downloads-menu')
            moved = run_actions(session, state, originals[0], destination, position, True, '02-download')
            require(len(server.requests) == before_requests, 'Rename, Move or Open sent a new HTTP request')
            checks = list(session.checks)
        with Session(args, out, name + '-restart', None, columns=width, rows=20, theme=theme, state=state,
                     extra_args=['--library']) as session:
            activate(session, 'Downloads', '03-downloads-after-restart')
            wait_book_list(session, '04-downloaded-book', True)
            clickCaption(session, '[ Open ]')
            position_matches(session, position, '05-restart-position')
            restart_checks = list(session.checks)
        require(len(server.requests) == before_requests, 'Restart and local Open sent a new HTTP request')
    return {'name': name, 'position': position, 'new_path': str(moved), 'checks': checks,
            'restart_checks': restart_checks, 'active_book': True, 'cancel_and_collision': True,
            'network_requests_after_acquisition': 0}


def source_byte(text):
    match = re.search(r'\bbyte\s+(\d+)\s*/', text)
    return int(match[1]) if match else None


def markdown_profile(args, out, theme):
    name = f'markdown-{theme}-32'
    root = out / (name + '-root')
    root.mkdir()
    destination = out / (name + '-destination')
    destination.mkdir()
    (destination / 'fixture-marker-dir').mkdir()
    old = root / 'old.md'
    state = out / (name + '-state')
    original = ('# Move\n\n' + ('LONG_PARAGRAPH ' * 500) + '\n\n' +
                ''.join(f'PARAGRAPH_{i:03d} with **bold** and `code`.\n\n' for i in range(120))).encode('utf-8')
    old.write_bytes(original)
    with Session(args, out, name, None, columns=32, rows=20, theme=theme, state=state,
                 extra_args=['--library-root', root, '--encoding', 'windows-1251']) as session:
        waitSettled(session, lambda t: 'Library' in t and 'old' in t and '1/1' in t, '01-markdown-library')
        session.send(ENTER)
        waitSettled(session, lambda t: '[Reading]' in t, '02-markdown-reading')
        session.send(PAGE_DOWN)
        text = waitSettled(session, lambda t: reading_mark(t) is not None and reading_mark(t)[1] > 0,
                           '03-markdown-reading-position')
        reading_before = reading_mark(text)
        session.send(TOGGLE)
        text = waitSettled(session, lambda t: '[Source]' in t and source_byte(t) is not None,
                           '04-markdown-source')
        source_before = source_byte(text)
        codec_profiles = {item.parent.name for item in state.glob('bounded-v1-*/*.xml')}
        require(len(codec_profiles) == 1, 'Explicit source codec has no unique position namespace')
        session.send(F1)
        waitSettled(session, lambda t: 'Library' in t and 'Rename' in t and '1/1' in t, '05-markdown-list')
        before = database_rows(state)
        rename_to(session, 'renamed.md', '06-markdown-rename')
        renamed = root / 'renamed.md'
        wait_result(session, renamed, state, '07-markdown-renamed')
        clear_reading_notice(session, '07-markdown-rename-notice-cleared')
        text = waitSettled(session, lambda t: '[Source]' in t and source_byte(t) is not None,
                           '08-markdown-source-resumed')
        require(source_byte(text) == source_before, 'Rename changed Markdown source byte')
        session.send(F1)
        waitSettled(session, lambda t: 'Library' in t and 'Move' in t and '1/1' in t, '09-markdown-list')
        move_to(session, destination, '10-markdown-move')
        moved = destination / 'renamed.md'
        wait_result(session, moved, state, '11-markdown-moved')
        clear_reading_notice(session, '11-markdown-move-notice-cleared')
        text = waitSettled(session, lambda t: '[Source]' in t and source_byte(t) is not None,
                           '12-markdown-source-resumed')
        source_after = source_byte(text)
        require(source_after == source_before, 'Move changed Markdown source byte')
        require({item.parent.name for item in state.glob('bounded-v1-*/*.xml')} == codec_profiles,
                'Relocation changed the explicit source codec namespace')
        require(not old.exists() and not renamed.exists() and moved.read_bytes() == original,
                'Markdown move lost or altered source bytes')
        assert_identity(before, database_rows(state), moved, False)
        session.send(TOGGLE)
        text = waitSettled(session, lambda t: '[Reading]' in t and reading_mark(t) is not None,
                           '13-markdown-exact-return')
        require(reading_mark(text) == reading_before,
                f'Markdown exact reading position changed: {reading_before} -> {reading_mark(text)}')
        checks = list(session.checks)
    return {'name': name, 'source_byte_before': source_before, 'source_byte_after': source_after, 'codec_profiles': sorted(codec_profiles),
            'reading_before': reading_before, 'reading_after': reading_mark(text), 'checks': checks}


def position_xml(state):
    positions = {}
    for path in state.rglob('*.xml'):
        if ET.parse(path).getroot().tag == 'position':
            positions[str(path.relative_to(state))] = path.read_bytes()
    return positions


def changed_source_profile(args, out):
    name = 'changed-source-dark-48'
    root = out / (name + '-root')
    root.mkdir()
    old = root / 'original.fb2'
    state = out / (name + '-state')
    original = book_bytes()
    old.write_bytes(original)
    target = root / 'renamed.fb2'
    with Session(args, out, name, None, columns=48, rows=20, theme='dark', state=state,
                 extra_args=['--library-root', root]) as session:
        wait_book_list(session, '01-changed-library', False)
        session.send(ENTER)
        before_position = save_position(session)
        session.send(F1)
        wait_book_list(session, '02-changed-library', False)
        previous = position_xml(state)
        require(previous, 'Expected a saved managed-position XML fixture')
        before = database_rows(state)
        altered = original + b'\n<!-- externally changed fixture -->\n'
        old.write_bytes(altered)
        rename_to(session, target.name, '03-changed-source')
        waitSettled(session, lambda t: 'Rename book' in t and ('Book changed' in t or 'book or catalogue' in t),
                    '04-changed-source-rejected')
        require(old.read_bytes() == altered and not target.exists() and database_rows(state) == before,
                'Changed source was moved or library state modified')
        require(position_xml(state) == previous, 'Changed source overwrote prior managed position')
        checks = list(session.checks)
    require(position_xml(state) == previous, 'Session shutdown overwrote position after changed-source refusal')
    return {'name': name, 'checks': checks, 'position_before': before_position,
            'position_xml_unchanged': True, 'source_not_moved': True}


def no_state_profile(args, out):
    name = 'no-state-dark-48'
    root = out / (name + '-root')
    root.mkdir()
    original = root / 'original.fb2'
    data = book_bytes()
    original.write_bytes(data)
    with Session(args, out, name, None, columns=48, rows=20, theme='dark', state=None,
                 extra_args=['--library-root', root]) as session:
        wait_book_list(session, '01-no-state-library', False)
        clickCaption(session, 'Rename')
        waitSettled(session, lambda t: 'Rename book' not in t and 'Library' in t, '02-rename-disabled')
        clickCaption(session, 'Move')
        waitSettled(session, lambda t: 'Select directory' not in t and 'Library' in t, '03-move-disabled')
        require(original.is_file() and original.read_bytes() == data and len(list(root.iterdir())) == 1,
                'Disabled no-state operation modified fixture')
        checks = list(session.checks)
    return {'name': name, 'checks': checks, 'filesystem_unchanged': True}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True, type=Path, help='Existing Reader executable, never builds.')
    parser.add_argument('--evidence-dir', required=True, type=Path, help='New isolated fixture/evidence directory.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing Windows ConPTY runtime; default system runtime.')
    parser.add_argument('--theme', choices=['dark', 'light', 'all'], default='all', help='Default both themes.')
    parser.add_argument('--columns', choices=[32, 48], type=int, help='Default both narrow widths.')
    parser.add_argument('--scope', choices=['local', 'downloads', 'all'], default='all', help='Default both scopes.')
    names = [f'{scope}-{theme}-{width}' for scope in ('local', 'download')
             for theme in ('dark', 'light') for width in (48, 32)] + [
        'no-state-dark-48', 'markdown-dark-32', 'markdown-light-32', 'changed-source-dark-48']
    parser.add_argument('--skip-profile', action='append', default=[], choices=names,
                        help='Skip a previously verified profile, repeatable.')
    args = parser.parse_args()
    out = args.evidence_dir.resolve()
    out.mkdir(parents=True, exist_ok=False)
    result = {'passed': False, 'profiles': [], 'physical_pixels_verified': False,
              'executable_sha256': hashlib.sha256(args.exe.read_bytes()).hexdigest()}
    try:
        for theme in (['dark', 'light'] if args.theme == 'all' else [args.theme]):
            for width in ([48, 32] if args.columns is None else [args.columns]):
                if args.scope in ('all', 'local') and f'local-{theme}-{width}' not in args.skip_profile:
                    result['profiles'].append(local_profile(args, out, theme, width))
                if args.scope in ('all', 'downloads') and f'download-{theme}-{width}' not in args.skip_profile:
                    result['profiles'].append(downloaded_profile(args, out, theme, width))
        if args.scope in ('all', 'local') and args.columns in (None, 32):
            for theme in (['dark', 'light'] if args.theme == 'all' else [args.theme]):
                if f'markdown-{theme}-32' not in args.skip_profile:
                    result['profiles'].append(markdown_profile(args, out, theme))
        if (args.scope in ('all', 'local') and args.theme in ('all', 'dark') and args.columns in (None, 48)
                and 'changed-source-dark-48' not in args.skip_profile):
            result['profiles'].append(changed_source_profile(args, out))
        if (args.scope in ('all', 'local') and args.theme in ('all', 'dark') and args.columns in (None, 48)
                and 'no-state-dark-48' not in args.skip_profile):
            result['profiles'].append(no_state_profile(args, out))
        require(result['profiles'], 'No unchecked profiles selected')
        result['passed'] = True
        print(f'Passed {len(result["profiles"])} terminal relocation profiles.')
        return 0
    except Exception as error:
        result['error'] = f'{type(error).__name__}: {error}'
        traceback.print_exc()
        return 1
    finally:
        (out / 'summary.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    raise SystemExit(main())
