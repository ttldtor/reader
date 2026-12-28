# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Headless DjVu interaction checks in an owned Windows ConPTY or Linux PTY.

Run: python tests/djvu_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Requires Python 3, a built Reader, and the repository's original DjVu/PDF samples.
Windows can use --conpty-dll with an existing modern runtime that passes SIXEL.
Creates private fixtures/state and bounded VT/text/JSON evidence; opens no GUI.
The evidence directory must not exist. Only owned child processes are closed.
Checks SIXEL transport and UI/state behavior, not physical pixels or smoothness.
Exit codes: 0 success/help, 1 assertion/runtime failure, 2 invalid arguments.
"""

from __future__ import annotations

import argparse
from contextlib import contextmanager
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
from comic_smoke import Session
from native_smoke import rasters, require, contents_visible, synthetic_graphics_profile
from reader_ui_smoke import openBook as open_path

F2 = b'\x1bOQ'
F4 = b'\x1bOS'
F8 = b'\x1b[19~'
F9 = b'\x1b[20~'
HOME = b'\x1b[H'
END = b'\x1b[F'
DOWN = b'\x1b[B'
ESCAPE = b'\x1b'
QUIT = b'\x11'


@contextmanager
def observed(command, dll, evidence, name):
    with Session(command, dll) as session:
        try:
            yield session
        except Exception:
            (evidence / (name + '-failure.txt')).write_text(session.text(), encoding='utf-8')
            (evidence / (name + '-failure.vt')).write_bytes(session.raw())
            raise


def raster_count(session):
    return len(rasters(session.session))


def page_ready(text, page):
    return f'page {page}/3' in text and '| DjVu' in text and 'Loading' not in text


def finish(session, evidence, name):
    (evidence / (name + '.txt')).write_text(session.text(), encoding='utf-8')
    session.send(QUIT)
    session.exit()
    (evidence / (name + '.vt')).write_bytes(session.raw())


def saved_djvu_position(state):
    entries = []
    for path in state.rglob('*.xml'):
        if path.name != 'recent.xml':
            attributes = ET.parse(path).getroot().attrib
            if attributes.get('source', '').lower().endswith('/format-original.djvu') or attributes.get('source', '').lower().endswith('\\format-original.djvu'):
                entries.append(attributes)
    require(len(entries) == 1, 'Expected one private DjVu reading position')
    return entries[0]


def interactive(exe, samples, evidence, state, dll, checks):
    book = samples / 'format-original.djvu'
    command = [exe, '--cell-size', '10x20', '--state-dir', state, book]
    with observed(command, dll, evidence, 'interactive') as session:
        session.wait(lambda text: page_ready(text, 1) and raster_count(session) > 0, 'Initial native DjVu and SIXEL')
        checks.append('native DjVu opens and emits complete SIXEL transport')

        session.send(F4)
        contents = session.wait(
            lambda text: contents_visible(text) and 'Color' in text and 'Monochrome' in text,
            'Authored DjVu outline',
        )
        require(contents.index('Color') < contents.index('Compound') < contents.index('Monochrome'),
                'DjVu outline was incorrectly replaced with page-number order')
        session.send(F2)
        session.wait(lambda text: 'Menu / Tab focus' in text, 'Leave contents for commands')
        session.send(F2)
        session.wait(lambda text: page_ready(text, 1), 'Contents dismissal preserves current page')
        checks.append('F2 leaves authored contents without following its selected destination')

        session.send(F4)
        session.wait(lambda text: contents_visible(text), 'Reopen authored outline')
        session.send(HOME + b'\r')
        session.wait(lambda text: page_ready(text, 2), 'First authored entry targets color page 2')
        session.send(F4)
        session.wait(lambda text: contents_visible(text), 'Select authored compound entry')
        session.send(HOME + DOWN + b'\r')
        session.wait(lambda text: page_ready(text, 3), 'Second authored entry targets compound page 3')
        session.send(b'\x1b[5~')
        session.wait(lambda text: page_ready(text, 2), 'Return to tall page 2')
        checks.append('authored outline destinations map to logical pages 2 and 3')

        session.send(F8)
        session.wait(lambda text: page_ready(text, 2) and 'fit-width 100%' in text, 'Tall DjVu fit width')
        before = raster_count(session)
        session.send(DOWN)
        session.wait(lambda text: page_ready(text, 2) and raster_count(session) > before, 'Down pans inside tall DjVu page')
        session.send(b'+')
        session.wait(lambda text: page_ready(text, 2) and '125%' in text, 'DjVu zoom')
        before = raster_count(session)
        session.send(DOWN)
        session.wait(lambda text: page_ready(text, 2) and raster_count(session) > before, 'Zoomed DjVu pan')
        checks.append('fit-width arrows pan a tall DjVu page and zoom keeps its logical page')

        session.send(b'\x1b[18~')
        session.wait(lambda text: 'page 2/3' in text and 'images hidden' in text,
                     'Hide DjVu page with F7')
        before = raster_count(session)
        session.send(b'\x1b[18~')
        session.wait(lambda text: page_ready(text, 2) and 'images hidden' not in text
                     and raster_count(session) > before, 'Show the same DjVu page with F7')
        checks.append('F7 hides and restores the DjVu raster without changing its page')

        session.send(F9)
        session.wait(lambda text: 'Recent books / Esc back' in text and 'format-original.djvu' in text,
                     'Recent list uses DjVu filename')
        session.send(ESCAPE)
        session.wait(lambda text: page_ready(text, 2), 'Recent dismissal restores DjVu page')
        checks.append('recent list exposes DjVu filename and returns without changing page')

        session.resize(55, 20)
        session.wait(lambda text: page_ready(text, 2), 'Compact DjVu resize')
        session.send(F2)
        session.wait(lambda text: 'Menu / Tab focus' in text and 'Open book' in text, 'Compact DjVu commands')
        session.send(F2)
        session.wait(lambda text: page_ready(text, 2), 'Return from compact commands')
        checks.append('compact resize and command focus retain the DjVu page')

        open_path(session, samples / 'format-original.pdf', 'DjVu to PDF file chooser')
        session.wait(lambda text: 'page 1/3' in text and '| PDF' in text, 'DjVu to PDF')
        open_path(session, book, 'PDF to DjVu file chooser')
        session.wait(lambda text: page_ready(text, 2) and '125%' in text, 'PDF back to saved DjVu page')
        checks.append('Ctrl+O switches DjVu and PDF while restoring DjVu page and zoom')

        open_path(session, evidence / 'missing-book.djvu', 'Missing DjVu file chooser')
        session.wait(lambda text: '[ Open book ]' in text and 'Path unavailable' in text,
                     'File chooser rejects the missing DjVu path')
        session.send(ESCAPE)
        session.wait(lambda text: '[ Open book ]' not in text and page_ready(text, 2) and '125%' in text,
                     'Cancelling the rejected path preserves the active DjVu page and zoom')
        session.send(F4)
        session.wait(lambda text: contents_visible(text), 'Recover focus through contents after chooser rejection')
        session.send(ESCAPE)
        session.wait(lambda text: page_ready(text, 2) and '125%' in text, 'Chooser rejection preserves active DjVu')
        checks.append('missing-path chooser rejection preserves the prior DjVu page/zoom and recoverable navigation')
        finish(session, evidence, 'interactive')


def restart(exe, book, evidence, state, dll, subsample, name):
    command = [exe, '--cell-size', '10x20', '--state-dir', state, '--djvu-subsample', str(subsample), book]
    with observed(command, dll, evidence, name) as session:
        session.wait(lambda text: page_ready(text, 2) and '125%' in text and raster_count(session) > 0,
                     'Saved DjVu page/zoom at ' + str(subsample) + ' subsample')
        frame = rasters(session.session)[-1]
        finish(session, evidence, name)
    return saved_djvu_position(state), frame


def fallback_contents(exe, original, evidence, dll, checks):
    payload = original.read_bytes()
    require(payload[:4] == b'AT&T' and payload[4:8] == b'FORM', 'Invalid DjVu IFF signature')
    end = 12 + int.from_bytes(payload[8:12], 'big')
    require(end == len(payload) and payload[12:16] == b'DJVM', 'Expected bundled DjVu FORM')
    offset = 16
    navm = []
    while offset < end:
        require(offset + 8 <= end, 'Truncated IFF chunk header')
        size = int.from_bytes(payload[offset + 4:offset + 8], 'big')
        payload_end = offset + 8 + size
        require(payload_end <= end, 'Truncated IFF chunk payload')
        next_offset = payload_end + (size & 1 if payload_end < end else 0)
        if payload[offset:offset + 4] == b'NAVM':
            navm.append(offset)
        offset = next_offset
    require(offset == end and len(navm) == 1, 'Expected exactly one top-level NAVM chunk')
    book = evidence / 'without-outline.djvu'
    detached = bytearray(payload)
    detached[navm[0]:navm[0] + 4] = b'JUNK'
    book.write_bytes(detached)
    command = [exe, '--cell-size', '10x20', '--state-dir', evidence / 'fallback-state', book]
    with observed(command, dll, evidence, 'fallback') as session:
        session.wait(lambda text: page_ready(text, 1) and raster_count(session) > 0, 'DjVu without outline')
        session.send(F4)
        session.wait(lambda text: contents_visible(text) and 'Page 1' in text and 'Page 2' in text and 'Page 3' in text,
                     'Fallback DjVu page list')
        require('Color' not in session.text(), 'Detached outline was incorrectly exposed')
        session.send(END + b'\r')
        session.wait(lambda text: page_ready(text, 3), 'Fallback page-list destination')
        finish(session, evidence, 'fallback')
    checks.append('DjVu without authored contents offers logical Page 1/2/3 navigation')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built native Reader executable')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New private evidence/state directory')
    parser.add_argument('--conpty-dll', type=Path,
                        help='Existing modern Windows ConPTY runtime DLL; omitted uses the system runtime')
    args = parser.parse_args()
    require(args.exe.is_file(), 'Build Reader first')
    require(args.conpty_dll is None or args.conpty_dll.is_file(), 'ConPTY runtime DLL does not exist')
    evidence = args.evidence_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=False)
    samples = Path(__file__).resolve().parents[1] / 'samples'
    state = evidence / 'state'
    checks = []
    try:
        interactive(args.exe.resolve(), samples, evidence, state, args.conpty_dll, checks)
        position = saved_djvu_position(state)
        require(position['page'] == 'page-2' and position['zoom'] == '125' and float(position['fraction']) > 0,
                'DjVu page, zoom or nonzero pan was not saved')
        same_subsample, full_frame = restart(args.exe.resolve(), samples / 'format-original.djvu', evidence, state,
                           args.conpty_dll, 1, 'restart-1')
        other_subsample, reduced_frame = restart(args.exe.resolve(), samples / 'format-original.djvu', evidence, state,
                            args.conpty_dll, 2, 'restart-2')
        require(full_frame != reduced_frame, 'DjVu subsampling did not change the raster')
        require(same_subsample['manifest'] == other_subsample['manifest'] == position['manifest'],
                'DjVu subsampling changed logical fingerprint')
        require(same_subsample['page'] == other_subsample['page'] == 'page-2', 'DjVu subsample change reset the logical page')
        require(abs(float(same_subsample['fraction']) - float(position['fraction'])) < 0.01 and
                abs(float(other_subsample['fraction']) - float(position['fraction'])) < 0.01,
                'DjVu restart or subsample change lost the fractional vertical reading anchor')
        checks.append('saved page, zoom and fractional pan survive restart and a DjVu subsample change')
        fallback_contents(args.exe.resolve(), samples / 'format-original.djvu', evidence, args.conpty_dll, checks)
        result = dict(passed=True, count=len(checks), checks=checks, physical_pixels_verified=False, host_capabilities=synthetic_graphics_profile())
    except Exception as error:
        result = dict(passed=False, checks=checks, error=repr(error), physical_pixels_verified=False, host_capabilities=synthetic_graphics_profile())
        (evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
        raise
    (evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
