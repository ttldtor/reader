# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Headless PDF interaction checks in an owned Windows ConPTY or Linux PTY.

Run: python tests/pdf_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Requires Python 3, a built Reader, and the repository's original PDF/EPUB samples.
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
    return f'page {page}/3' in text and '| PDF' in text and 'Loading' not in text


def finish(session, evidence, name):
    (evidence / (name + '.txt')).write_text(session.text(), encoding='utf-8')
    session.send(QUIT)
    session.exit()
    (evidence / (name + '.vt')).write_bytes(session.raw())


def saved_pdf_position(state):
    entries = []
    for path in state.rglob('*.xml'):
        if path.name != 'recent.xml':
            attributes = ET.parse(path).getroot().attrib
            if attributes.get('page', '').startswith('page-'):
                entries.append(attributes)
    require(len(entries) == 1, 'Expected one private PDF reading position')
    return entries[0]


def interactive(exe, samples, evidence, state, dll, checks):
    book = samples / 'format-original.pdf'
    command = [exe, '--cell-size', '10x20', '--state-dir', state, book]
    with observed(command, dll, evidence, 'interactive') as session:
        session.wait(lambda text: page_ready(text, 1) and raster_count(session) > 0, 'Initial native PDF and SIXEL')
        checks.append('native PDF opens and emits complete SIXEL transport')

        session.send(F4)
        contents = session.wait(
            lambda text: contents_visible(text) and 'Landscape first in outline' in text and 'Tall page' in text,
            'Authored PDF outline',
        )
        require(contents.index('Landscape first in outline') < contents.index('Cover') < contents.index('Tall page'),
                'PDF outline was incorrectly replaced with page-number order')
        session.send(F2)
        session.wait(lambda text: 'Menu / Tab focus' in text, 'Leave contents for commands')
        session.send(F2)
        session.wait(lambda text: page_ready(text, 1), 'Contents dismissal preserves current page')
        checks.append('F2 leaves authored contents without following its selected destination')

        session.send(F4)
        session.wait(lambda text: contents_visible(text), 'Reopen authored outline')
        session.send(HOME + b'\r')
        session.wait(lambda text: page_ready(text, 3), 'First authored entry targets landscape page 3')
        session.send(F4)
        session.wait(lambda text: contents_visible(text), 'Select authored tall-page entry')
        session.send(END + b'\r')
        session.wait(lambda text: page_ready(text, 2), 'Last authored entry targets tall page 2')
        checks.append('authored outline destinations map to logical pages 3 and 2')

        session.send(F8)
        session.wait(lambda text: page_ready(text, 2) and 'fit-width 100%' in text, 'Tall PDF fit width')
        before = raster_count(session)
        session.send(DOWN)
        session.wait(lambda text: page_ready(text, 2) and raster_count(session) > before, 'Down pans inside tall PDF page')
        session.send(b'+')
        session.wait(lambda text: page_ready(text, 2) and '125%' in text, 'PDF zoom')
        before = raster_count(session)
        session.send(DOWN)
        session.wait(lambda text: page_ready(text, 2) and raster_count(session) > before, 'Zoomed PDF pan')
        checks.append('fit-width arrows pan a tall PDF page and zoom keeps its logical page')

        session.send(b'\x1b[18~')
        session.wait(lambda text: 'page 2/3' in text and 'images hidden' in text,
                     'Hide PDF page with F7')
        before = raster_count(session)
        session.send(b'\x1b[18~')
        session.wait(lambda text: page_ready(text, 2) and 'images hidden' not in text
                     and raster_count(session) > before, 'Show the same PDF page with F7')
        checks.append('F7 hides and restores the PDF raster without changing its page')

        session.send(F9)
        session.wait(lambda text: 'Recent books / Esc back' in text and 'Reader original PDF' in text,
                     'Recent list uses authored PDF metadata title')
        session.send(ESCAPE)
        session.wait(lambda text: page_ready(text, 2), 'Recent dismissal restores PDF page')
        checks.append('recent list exposes authored PDF title and returns without changing page')

        session.resize(55, 20)
        session.wait(lambda text: page_ready(text, 2), 'Compact PDF resize')
        session.send(F2)
        session.wait(lambda text: 'Menu / Tab focus' in text and 'Open book' in text, 'Compact PDF commands')
        session.send(F2)
        session.wait(lambda text: page_ready(text, 2), 'Return from compact commands')
        checks.append('compact resize and command focus retain the PDF page')

        open_path(session, samples / 'format-original.epub', 'PDF to EPUB file chooser')
        session.wait(lambda text: 'Spine first' in text and '| reading' in text, 'PDF to reflow EPUB')
        open_path(session, book, 'EPUB to PDF file chooser')
        session.wait(lambda text: page_ready(text, 2) and '125%' in text, 'EPUB back to saved PDF page')
        checks.append('Ctrl+O switches PDF and EPUB while restoring PDF page and zoom')

        open_path(session, evidence / 'missing-book.pdf', 'Missing PDF file chooser')
        session.wait(lambda text: '[ Open book ]' in text and 'Path unavailable' in text,
                     'File chooser rejects the missing PDF path')
        session.send(ESCAPE)
        session.wait(lambda text: '[ Open book ]' not in text and page_ready(text, 2) and '125%' in text,
                     'Cancelling the rejected path preserves the active PDF page and zoom')
        session.send(F4)
        session.wait(lambda text: contents_visible(text), 'Recover focus through contents after chooser rejection')
        session.send(ESCAPE)
        session.wait(lambda text: page_ready(text, 2) and '125%' in text, 'Chooser rejection preserves active PDF')
        checks.append('missing-path chooser rejection preserves the prior PDF page/zoom and recoverable navigation')
        finish(session, evidence, 'interactive')


def restart(exe, book, evidence, state, dll, dpi, name):
    command = [exe, '--cell-size', '10x20', '--state-dir', state, '--pdf-dpi', str(dpi), book]
    with observed(command, dll, evidence, name) as session:
        session.wait(lambda text: page_ready(text, 2) and '125%' in text and raster_count(session) > 0,
                     'Saved PDF page/zoom at ' + str(dpi) + ' DPI')
        finish(session, evidence, name)
    return saved_pdf_position(state)


def fallback_contents(exe, original, evidence, dll, checks):
    payload = original.read_bytes()
    reference = b'/Outlines 10 0 R'
    require(payload.count(reference) == 1, 'Original PDF catalog fixture changed')
    book = evidence / 'without-outline.pdf'
    # Keep all object offsets and xref entries intact while removing only the catalog reference.
    book.write_bytes(payload.replace(reference, b' ' * len(reference)))
    command = [exe, '--cell-size', '10x20', '--state-dir', evidence / 'fallback-state', book]
    with observed(command, dll, evidence, 'fallback') as session:
        session.wait(lambda text: page_ready(text, 1) and raster_count(session) > 0, 'PDF without outline')
        session.send(F4)
        session.wait(lambda text: contents_visible(text) and 'Page 1' in text and 'Page 2' in text and 'Page 3' in text,
                     'Fallback PDF page list')
        require('Landscape first in outline' not in session.text(), 'Detached outline was incorrectly exposed')
        session.send(END + b'\r')
        session.wait(lambda text: page_ready(text, 3), 'Fallback page-list destination')
        finish(session, evidence, 'fallback')
    checks.append('PDF without authored contents offers logical Page 1/2/3 navigation')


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
        position = saved_pdf_position(state)
        require(position['page'] == 'page-2' and position['zoom'] == '125' and float(position['fraction']) > 0,
                'PDF page, zoom or nonzero pan was not saved')
        same_dpi = restart(args.exe.resolve(), samples / 'format-original.pdf', evidence, state,
                           args.conpty_dll, 144, 'restart-144')
        other_dpi = restart(args.exe.resolve(), samples / 'format-original.pdf', evidence, state,
                            args.conpty_dll, 72, 'restart-72')
        require(same_dpi['page'] == other_dpi['page'] == 'page-2', 'PDF DPI change reset the logical page')
        require(abs(float(same_dpi['fraction']) - float(position['fraction'])) < 0.01 and
                abs(float(other_dpi['fraction']) - float(position['fraction'])) < 0.01,
                'PDF restart or DPI change lost the fractional vertical reading anchor')
        checks.append('saved page, zoom and fractional pan survive restart and a PDF DPI change')
        fallback_contents(args.exe.resolve(), samples / 'format-original.pdf', evidence, args.conpty_dll, checks)
        result = dict(passed=True, count=len(checks), checks=checks, physical_rendering_verified=False,
                      host_capabilities=synthetic_graphics_profile())
    except Exception as error:
        result = dict(passed=False, checks=checks, error=repr(error), physical_rendering_verified=False,
                      host_capabilities=synthetic_graphics_profile())
        (evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
        raise
    (evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
