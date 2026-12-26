# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Verify cross-volume Move using an existing Reader and owned fixtures.

Run: python tests/cross_volume_ui_smoke.py --exe BUILD/reader --evidence-dir NEW_D_DIR
     --other-volume-root NEW_C_DIR
Both directories must be new, have existing parents and be on different volumes.
Creates only original test books and state; retains both fixture roots as evidence.
Tests local and acquired books in 32/48 columns and both themes, exact bytes,
reading positions, identity, offline restart, cancellation and target collision.
Two Markdown profiles verify explicit codec and exact Reading/Source position.
Uses only an owned loopback OPDS server and existing Reader/ConPTY; no build,
user books, public network or dependency installation. Writes terminal VT/cell
snapshots and input traces; these are not physical screenshots or timing data.
--skip-profile is repeatable for earlier completed profiles on the same binary.
Exit 0 success/help, 1 check/I/O failure, 2 invalid inputs. --help creates nothing
and needs no inputs; only owned children and servers are launched and closed.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import sys
import traceback

sys.dont_write_bytecode = True
import opds_acquisition_smoke as acquisition
from markdown_source_smoke import TOGGLE, activate
from native_smoke import reading_mark, require
from reader_ui_smoke import Session, clickCaption, clickDialogControl, replaceDialogPath, waitSettled
from relink_ui_smoke import book_bytes, database_rows, resize_roundtrip, save_position, settled_mark
from relocation_ui_smoke import assert_identity, clear_reading_notice, source_byte, wait_book_list

ENTER = b'\r'
ESCAPE = b'\x1b'
F1 = b'\x1bOP'
PAGE_DOWN = b'\x1b[6~'


def volume_id(path):
    """Return Windows volume GUID or POSIX device ID for an existing directory."""
    if os.name != 'nt':
        return str(os.stat(path).st_dev)
    kernel = ctypes.WinDLL('kernel32', use_last_error=True)
    kernel.GetVolumePathNameW.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint32]
    kernel.GetVolumePathNameW.restype = ctypes.c_int
    kernel.GetVolumeNameForVolumeMountPointW.argtypes = [ctypes.c_wchar_p, ctypes.c_wchar_p, ctypes.c_uint32]
    kernel.GetVolumeNameForVolumeMountPointW.restype = ctypes.c_int
    mount = ctypes.create_unicode_buffer(32768)
    guid = ctypes.create_unicode_buffer(32768)
    if not kernel.GetVolumePathNameW(str(path.resolve()), mount, len(mount)):
        raise OSError(ctypes.get_last_error(), 'Cannot resolve fixture volume mount')
    if not kernel.GetVolumeNameForVolumeMountPointW(mount.value, guid, len(guid)):
        raise OSError(ctypes.get_last_error(), 'Cannot resolve fixture volume GUID')
    return guid.value.casefold()


def select_destination(session, destination, label):
    clickCaption(session, 'Move')
    waitSettled(session, lambda t: 'Select directory' in t and 'Path' in t, label + '-dialog')
    replaceDialogPath(session, destination)
    session.send(ENTER)
    waitSettled(session, lambda t: 'Select directory' in t and 'fixture-marker-dir' in t and
                'Current folder' in t, label + '-destination')
    clickDialogControl(session, 'Current folder')
    waitSettled(session, lambda t: 'Select directory' not in t, label + '-selected')


def wait_move(session, old, target, state, label, markdown=False):
    def complete(text):
        rows = database_rows(state)['locations']
        ui = 'Book moved.' in text or (markdown and '[Source]' in text)
        return (ui and target.is_file() and not old.exists() and len(rows) == 1 and
                Path(rows[0][1]) == target.resolve() and 'Select directory' not in text)
    return waitSettled(session, complete, label)


def position_matches(session, expected, label):
    observed = settled_mark(session, label)
    require(observed == expected, f'Reading position changed: before={expected}, after={observed}')


def cross_actions(session, state, old, destination, position, downloaded, scope, conflict):
    label = '02-' + scope
    before = database_rows(state)
    original = old.read_bytes()
    require(len(before['locations']) == 1 and Path(before['locations'][0][1]) == old.resolve(),
            'Unexpected registered path')
    wait_book_list(session, label + '-list', downloaded)
    resize_roundtrip(session, session.observe().columns, label + '-resize')
    if conflict:
        clickCaption(session, 'Move')
        waitSettled(session, lambda t: 'Select directory' in t and 'Path' in t, label + '-cancel-dialog')
        session.send(ESCAPE)
        wait_book_list(session, label + '-cancelled', downloaded)
        require(old.read_bytes() == original and database_rows(state) == before,
                'Cancelled chooser changed source or catalogue')
        sentinel = destination / old.name
        sentinel.write_bytes(b'owned sentinel; destination must not be overwritten\n')
        sentinel_bytes = sentinel.read_bytes()
        select_destination(session, destination, label + '-collision')
        waitSettled(session, lambda t: 'Destination' in t and 'Library' in t, label + '-collision-rejected')
        require(sentinel.read_bytes() == sentinel_bytes and old.read_bytes() == original and
                database_rows(state) == before, 'Occupied target changed a file or catalogue')
        sentinel.unlink()
        wait_book_list(session, label + '-after-collision', downloaded)
    select_destination(session, destination, label + '-move')
    moved = destination / old.name
    wait_move(session, old, moved, state, label + '-moved')
    clear_reading_notice(session, label + '-notice-cleared')
    require(moved.read_bytes() == original and not old.exists(), 'Cross-volume move altered or retained source bytes')
    assert_identity(before, database_rows(state), moved, downloaded)
    if 'ORIGINAL PARAGRAPH' not in session.text() or 'Library' in session.text():
        if downloaded:
            clickCaption(session, '[ Open ]')
        else:
            session.send(ENTER)
    position_matches(session, position, label + '-restored')
    return moved


def local_profile(args, out, other, theme, width):
    name = f'local-{theme}-{width}'
    root = out / (name + '-root')
    root.mkdir()
    destination = other / name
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
        moved = cross_actions(session, state, old, destination, position, False, 'local',
                              theme == 'dark' and width == 48)
        checks = list(session.checks)
    with Session(args, out, name + '-restart', None, columns=width, rows=20, theme=theme, state=state,
                 extra_args=['--library']) as session:
        wait_book_list(session, '03-library-restart', False)
        session.send(ENTER)
        position_matches(session, position, '04-position-after-restart')
        restart_checks = list(session.checks)
    return {'name': name, 'position': position, 'new_path': str(moved), 'checks': checks,
            'restart_checks': restart_checks, 'active_book': True, 'cancel_and_collision': theme == 'dark' and width == 48}


def downloaded_profile(args, out, other, theme, width):
    name = f'download-{theme}-{width}'
    state = out / (name + '-state')
    downloads = out / (name + '-downloads')
    destination = other / name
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
            require(len(originals) == 1 and server.book_requests() == 1, 'Expected one acquisition')
            before_requests = len(server.requests)
            server.reject_book = True
            activate(session, 'Downloads', '01-downloads-menu')
            moved = cross_actions(session, state, originals[0], destination, position, True, 'download', False)
            require(len(server.requests) == before_requests, 'Move or Open sent an extra HTTP request')
            checks = list(session.checks)
        with Session(args, out, name + '-restart', None, columns=width, rows=20, theme=theme, state=state,
                     extra_args=['--library']) as session:
            activate(session, 'Downloads', '03-downloads-restart')
            wait_book_list(session, '04-download-list', True)
            clickCaption(session, '[ Open ]')
            position_matches(session, position, '05-position-after-restart')
            restart_checks = list(session.checks)
        require(len(server.requests) == before_requests, 'Restart or local Open sent an extra HTTP request')
    return {'name': name, 'position': position, 'new_path': str(moved), 'checks': checks,
            'restart_checks': restart_checks, 'active_book': True, 'network_requests_after_acquisition': 0}


def markdown_profile(args, out, other, theme):
    name = f'markdown-{theme}-32'
    root = out / (name + '-root')
    root.mkdir()
    destination = other / name
    destination.mkdir()
    (destination / 'fixture-marker-dir').mkdir()
    old = root / 'original.md'
    state = out / (name + '-state')
    original = ('# Move\n\n' + ('LONG_PARAGRAPH ' * 500) + '\n\n' +
                ''.join(f'PARAGRAPH_{i:03d} with **bold** and `code`.\n\n' for i in range(120))).encode('utf-8')
    old.write_bytes(original)
    with Session(args, out, name, None, columns=32, rows=20, theme=theme, state=state,
                 extra_args=['--library-root', root, '--encoding', 'windows-1251']) as session:
        waitSettled(session, lambda t: 'Library' in t and 'original' in t and '1/1' in t, '01-markdown-library')
        session.send(ENTER)
        waitSettled(session, lambda t: '[Reading]' in t, '02-reading')
        session.send(PAGE_DOWN)
        text = waitSettled(session, lambda t: reading_mark(t) is not None and reading_mark(t)[1] > 0,
                           '03-reading-position')
        reading_before = reading_mark(text)
        session.send(TOGGLE)
        text = waitSettled(session, lambda t: '[Source]' in t and source_byte(t) is not None, '04-source')
        source_before = source_byte(text)
        codec_profiles = {item.parent.name for item in state.glob('bounded-v1-*/*.xml')}
        require(len(codec_profiles) == 1, 'Explicit source codec has no unique position namespace')
        session.send(F1)
        waitSettled(session, lambda t: 'Library' in t and 'Move' in t and '1/1' in t, '05-library')
        before = database_rows(state)
        select_destination(session, destination, '06-markdown-move')
        moved = destination / old.name
        wait_move(session, old, moved, state, '07-markdown-moved', markdown=True)
        clear_reading_notice(session, '07-markdown-notice-cleared')
        text = waitSettled(session, lambda t: '[Source]' in t and source_byte(t) is not None, '08-source-resumed')
        source_after = source_byte(text)
        require(source_after == source_before, 'Cross-volume move changed Markdown source byte')
        require({item.parent.name for item in state.glob('bounded-v1-*/*.xml')} == codec_profiles,
                'Cross-volume move changed explicit codec namespace')
        require(not old.exists() and moved.read_bytes() == original, 'Markdown source was lost or changed')
        assert_identity(before, database_rows(state), moved, False)
        session.send(TOGGLE)
        text = waitSettled(session, lambda t: '[Reading]' in t and reading_mark(t) is not None,
                           '09-reading-exact-return')
        require(reading_mark(text) == reading_before,
                f'Exact reading position changed: {reading_before} -> {reading_mark(text)}')
        checks = list(session.checks)
    return {'name': name, 'source_byte_before': source_before, 'source_byte_after': source_after,
            'reading_before': reading_before, 'reading_after': reading_mark(text),
            'codec_profiles': sorted(codec_profiles), 'checks': checks}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True, type=Path, help='Existing Reader executable; never builds.')
    parser.add_argument('--evidence-dir', required=True, type=Path, help='New source-volume fixture/evidence directory.')
    parser.add_argument('--other-volume-root', required=True, type=Path,
                        help='New exclusive fixture root on another volume; existing parent required.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing Windows ConPTY runtime; default system runtime.')
    parser.add_argument('--theme', choices=['dark', 'light', 'all'], default='all', help='Default both themes.')
    parser.add_argument('--columns', choices=[32, 48], type=int, help='Default both narrow widths.')
    parser.add_argument('--scope', choices=['local', 'downloads', 'all'], default='all', help='Default both scopes.')
    names = [f'{scope}-{theme}-{width}' for scope in ('local', 'download')
             for theme in ('dark', 'light') for width in (48, 32)] + ['markdown-dark-32', 'markdown-light-32']
    parser.add_argument('--skip-profile', action='append', default=[], choices=names,
                        help='Skip an already verified profile; repeatable.')
    args = parser.parse_args()
    out = args.evidence_dir.absolute()
    other = args.other_volume_root.absolute()
    if out.exists() or other.exists() or not out.parent.is_dir() or not other.parent.is_dir():
        parser.error('Both roots must be new and have existing parent directories')
    out_volume = volume_id(out.parent)
    other_volume = volume_id(other.parent)
    if out_volume == other_volume:
        parser.error('Fixture roots must be on genuinely different volumes')
    out.mkdir(exist_ok=False)
    other.mkdir(exist_ok=False)
    result = {'passed': False, 'profiles': [], 'physical_pixels_verified': False,
              'source_volume': out_volume, 'destination_volume': other_volume, 'other_volume_root': str(other),
              'executable_sha256': hashlib.sha256(args.exe.read_bytes()).hexdigest()}
    try:
        for theme in (['dark', 'light'] if args.theme == 'all' else [args.theme]):
            for width in ([48, 32] if args.columns is None else [args.columns]):
                if args.scope in ('all', 'local') and f'local-{theme}-{width}' not in args.skip_profile:
                    result['profiles'].append(local_profile(args, out, other, theme, width))
                if args.scope in ('all', 'downloads') and f'download-{theme}-{width}' not in args.skip_profile:
                    result['profiles'].append(downloaded_profile(args, out, other, theme, width))
        if args.scope in ('all', 'local') and args.columns in (None, 32):
            for theme in (['dark', 'light'] if args.theme == 'all' else [args.theme]):
                if f'markdown-{theme}-32' not in args.skip_profile:
                    result['profiles'].append(markdown_profile(args, out, other, theme))
        require(result['profiles'], 'No unchecked profiles selected')
        result['passed'] = True
        print(f'Passed {len(result["profiles"])} cross-volume terminal profiles.')
        return 0
    except Exception as error:
        result['error'] = f'{type(error).__name__}: {error}'
        traceback.print_exc()
        return 1
    finally:
        (out / 'summary.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    raise SystemExit(main())
