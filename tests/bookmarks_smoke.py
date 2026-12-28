# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Exercise named bookmarks through owned Reader terminal sessions.

Run: python tests/bookmarks_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR
Requires Python 3 and an existing Reader. --conpty-dll optionally selects an
installed Windows runtime. --scenario selects crud, relocation or all (default).
Creates original FB2 fixtures, private state, a loopback OPDS server for relocation,
and actual VT, input traces and text/color JSON in a new evidence directory.
Checks Ctrl+D, Alt+B, rename, confirmed/cancelled deletion, jump, restart and resize
at 32/48 columns in dark/light themes. Relocation checks managed local and OPDS
book identity, rename and same-volume move without another download. No builds,
user books or state, external services or user processes. Owned children close
on exit. Cell captures are not physical screenshots or timing/FPS measurements.
Exit: 0 pass/help, 1 runtime/check/I/O error, 2 invalid arguments. --help requires
no executable, creates no files and starts no processes.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys
import traceback
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
from native_smoke import reading_mark, require
from reader_ui_smoke import Session, clickCaption, waitSettled
from relink_ui_smoke import book_bytes, database_rows
from relocation_ui_smoke import rename_to, move_to, assert_identity
from markdown_source_smoke import activate
import opds_acquisition_smoke as acquisition

ADD = b'\x04'
LIST = b'\x1bb'
ESCAPE = b'\x1b'
ENTER = b'\r'
DELETE = b'\x1b[3~'


def marks(state):
    path = state / 'bookmarks' / 'bookmarks.xml'
    if not path.exists():
        return []
    return ET.parse(path).getroot().findall('./book/mark')


def add(session, state, count, label):
    session.send(ADD)
    waitSettled(session, lambda t: len(marks(state)) == count and 'Bookmark added' in t, label)
    require('Rename F2' not in session.text(), 'Ctrl+D unexpectedly opened a modal')
    return marks(state)[-1].get('id')


def show(session, label):
    session.send(LIST)
    return waitSettled(session, lambda t: 'Bookmarks' in t and 'Rename F2' in t, label)


def close(session, label):
    session.send(ESCAPE)
    return waitSettled(session, lambda t: 'Rename F2' not in t and reading_mark(t) is not None, label)


def rename(session, state, title, label, resize=False):
    session.send(b'\x1bOQ')
    waitSettled(session, lambda t: 'Bookmark name' in t and 'Save' in t, label + '-editor')
    session.send(b'\x01' + DELETE * 256 + title.encode('utf-8'))
    waitSettled(session, lambda t: title in t, label + '-draft')
    if resize:
        for width in (32, 48):
            session.resize(width, 24)
            waitSettled(session, lambda t: title in t and 'Save' in t and session.observe().columns == width,
                        label + f'-draft-{width}')
    session.send(ENTER)
    waitSettled(session, lambda t: 'Bookmark name' not in t and
                any(m.findtext('title') == title for m in marks(state)), label + '-saved')


def jump(session, expected, label):
    session.send(ENTER)
    waitSettled(session, lambda t: 'Rename F2' not in t and 'Bookmark opened' in t, label + '-opened')
    session.send(ESCAPE)
    text = waitSettled(session, lambda t: reading_mark(t) == expected, label)
    require(reading_mark(text) == expected, 'Bookmark jump restored a different logical position')


def crud(args, out, theme, width):
    name = f'crud-{theme}-{width}'
    book = out / (name + '.fb2')
    state = out / (name + '-state')
    book.write_bytes(book_bytes())
    with Session(args, out, name, book, columns=width, rows=24, theme=theme, state=state) as s:
        text = waitSettled(s, lambda t: reading_mark(t) is not None and 'ORIGINAL' in t, '01-reading')
        first = reading_mark(text)
        first_id = add(s, state, 1, '02-first-added')
        show(s, '03-list')
        rename(s, state, 'First place', '04-first-name', resize=width == 48)
        close(s, '05-close')
        s.send(b'\x1b[6~' * 3)
        text = waitSettled(s, lambda t: reading_mark(t) is not None and reading_mark(t) != first, '06-further')
        second = reading_mark(text)
        second_id = add(s, state, 2, '07-second-added')
        require(first_id != second_id, 'Bookmark IDs reused')
        show(s, '08-two-marks')
        s.send(b'\x1b[F')
        rename(s, state, 'Later place', '09-second-name')
        s.send(b'\x1b[H')
        jump(s, first, '10-jump-first')
        show(s, '11-list-again')
        s.send(b'\x1b[F')
        s.send(DELETE)
        waitSettled(s, lambda t: 'Delete this bookmark?' in t, '12-confirm-delete')
        s.send(ESCAPE)
        waitSettled(s, lambda t: 'Delete this bookmark?' not in t and 'Rename F2' in t, '13-kept')
        require(len(marks(state)) == 2, 'Cancelling deletion removed a bookmark')
        s.send(DELETE)
        waitSettled(s, lambda t: 'Delete this bookmark?' in t, '14-delete-again')
        s.send(ENTER)
        waitSettled(s, lambda t: len(marks(state)) == 1 and 'Rename F2' in t, '15-deleted')
        require(marks(state)[0].get('id') == first_id, 'Delete removed the wrong ID')
        close(s, '16-finished')
    with Session(args, out, name + '-restart', book, columns=width, rows=24, theme=theme, state=state) as s:
        waitSettled(s, lambda t: reading_mark(t) is not None, '01-reopened')
        s.send(b'\x1b[F')
        waitSettled(s, lambda t: reading_mark(t) is not None and reading_mark(t) != first, '02-end')
        text = show(s, '03-persisted-list')
        require('First place' in text and 'Later place' not in text, 'Restart lost renamed/deleted state')
        jump(s, first, '04-persisted-jump')
    return dict(name=name, first=first, second=second, retained_id=first_id, deleted_id=second_id)


def clear_reading_notice(session, label):
    if 'Book renamed.' in session.text() or 'Book moved.' in session.text():
        session.send(ESCAPE)
        waitSettled(session, lambda t: 'Book renamed.' not in t and 'Book moved.' not in t, label)


def relocate_actions(s, state, old, destination, downloaded, label):
    first = reading_mark(waitSettled(s, lambda t: reading_mark(t) is not None, label + '-ready'))
    s.send(b'\x1b[6~' * 3)
    position = reading_mark(waitSettled(s, lambda t: reading_mark(t) is not None and reading_mark(t) != first,
                                       label + '-position'))
    mark_id = add(s, state, 1, label + '-add')
    show(s, label + '-list')
    rename(s, state, 'Moved book place', label + '-name')
    close(s, label + '-close')
    before = database_rows(state)
    if downloaded:
        activate(s, 'Downloads', label + '-downloads')
    else:
        s.send(b'\x1bOP')
    waitSettled(s, lambda t: 'Rename' in t and 'Move' in t and 'Find file' in t, label + '-library')
    rename_to(s, 'renamed.fb2', label + '-rename')
    renamed = old.parent / 'renamed.fb2'
    waitSettled(s, lambda t: renamed.is_file() and 'Rename book' not in t and
                Path(database_rows(state)['locations'][0][1]) == renamed.resolve(), label + '-renamed')
    clear_reading_notice(s, label + '-clear-rename')
    s.send(b'\x1bOP')
    if downloaded:
        activate(s, 'Downloads', label + '-downloads-again')
    waitSettled(s, lambda t: 'Move' in t and 'Find file' in t, label + '-library-again')
    move_to(s, destination, label + '-move')
    moved = destination / 'renamed.fb2'
    waitSettled(s, lambda t: moved.is_file() and 'Select directory' not in t and
                Path(database_rows(state)['locations'][0][1]) == moved.resolve(), label + '-moved')
    clear_reading_notice(s, label + '-clear-move')
    waitSettled(s, lambda t: reading_mark(t) is not None, label + '-reading')
    s.send(b'\x1b[F')
    waitSettled(s, lambda t: reading_mark(t) is not None and reading_mark(t) != position, label + '-end')
    require('Moved book place' in show(s, label + '-preserved'), 'Relocation lost bookmark title')
    jump(s, position, label + '-jump-after-move')
    require(marks(state)[0].get('id') == mark_id, 'Relocation changed stable bookmark ID')
    assert_identity(before, database_rows(state), moved, downloaded)
    return moved, position, mark_id


def relocation(args, out, theme, width, downloaded):
    name = f'move-{"opds" if downloaded else "local"}-{theme}-{width}'
    root, destination = out / (name + '-root'), out / (name + '-destination')
    root.mkdir(); destination.mkdir(); (destination / 'fixture-marker-dir').mkdir()
    state = out / (name + '-state')
    if downloaded:
        acquisition.book_bytes = book_bytes
        with acquisition.Catalogue() as server:
            with Session(args, out, name, None, columns=width, rows=24, theme=theme, state=state,
                         extra_args=['--opds', server.url, '--download-dir', root]) as s:
                waitSettled(s, lambda t: acquisition.TITLE in t and 'OPDS 1/' in t, '01-provider')
                s.send(ENTER)
                waitSettled(s, lambda t: 'Download FB2' in t, '02-format')
                s.send(ENTER)
                waitSettled(s, lambda t: reading_mark(t) is not None, '03-downloaded')
                old = next(root.glob('*.fb2'))
                require(server.book_requests() == 1, 'Expected one initial download')
                requests = len(server.requests); server.reject_book = True
                moved, position, mark_id = relocate_actions(s, state, old, destination, True, '04-opds')
                require(len(server.requests) == requests, 'Bookmarks or move caused another HTTP request')
    else:
        old = root / 'original.fb2'; old.write_bytes(book_bytes())
        with Session(args, out, name, None, columns=width, rows=24, theme=theme, state=state,
                     extra_args=['--library-root', root]) as s:
            waitSettled(s, lambda t: 'Relink Fixture' in t and 'Ready' in t, '01-library')
            s.send(ENTER)
            moved, position, mark_id = relocate_actions(s, state, old, destination, False, '02-local')
    with Session(args, out, name + '-restart', moved, columns=width, rows=24, theme=theme, state=state) as s:
        waitSettled(s, lambda t: reading_mark(t) is not None, '01-restarted')
        require('Moved book place' in show(s, '02-retained'), 'Restart after move lost bookmark')
        jump(s, position, '03-jump')
    return dict(name=name, position=position, id=mark_id, downloaded=downloaded)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, help='Existing Reader executable; required except --help')
    parser.add_argument('--conpty-dll', type=Path, help='Optional existing Windows ConPTY runtime')
    parser.add_argument('--evidence-dir', type=Path, help='New output directory; required except --help')
    parser.add_argument('--scenario', choices=('all', 'crud', 'relocation'), default='all')
    parser.add_argument('--profile', choices=('dark-48', 'dark-32', 'light-48', 'light-32'),
                        help='Run one profile; default runs both themes at 32 and 48 columns')
    args = parser.parse_args()
    if not args.exe or not args.evidence_dir:
        parser.error('--exe and --evidence-dir are required')
    args.evidence_dir.mkdir(parents=True, exist_ok=False)
    result = dict(passed=False, exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(), profiles=[])
    try:
        for theme in ('dark', 'light'):
            for width in (48, 32):
                if args.profile and args.profile != f'{theme}-{width}':
                    continue
                if args.scenario in ('all', 'crud'):
                    result['profiles'].append(crud(args, args.evidence_dir, theme, width))
                if args.scenario in ('all', 'relocation'):
                    for downloaded in (False, True):
                        result['profiles'].append(relocation(args, args.evidence_dir, theme, width, downloaded))
        result['passed'] = True
    except Exception:
        result['error'] = traceback.format_exc()
        raise
    finally:
        (args.evidence_dir / 'summary.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print('Named bookmark terminal checks passed.')


if __name__ == '__main__':
    main()
