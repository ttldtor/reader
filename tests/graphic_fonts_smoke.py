# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Exercise independent graphic font choices in owned hidden terminals.

Run: python tests/graphic_fonts_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY
Requires Reader built with native math and diagrams and Python 3. Optional --conpty-dll
selects an existing Windows runtime. Captures VT, input traces, reconstructed cells,
SIXEL PNGs, saved preferences and result.json in a new evidence directory. Children
are owned and closed by the existing Session helper. VT reconstruction and decoded
SIXEL are not physical terminal pixel observations.
Exit 0: all checks pass/help; 1: runtime or assertion failure; 2: invalid arguments.
"""
from __future__ import annotations
import argparse
import hashlib
import json
import re
from pathlib import Path
import xml.etree.ElementTree as ET

from native_graphics_smoke import DOCUMENT, capture_graphics
from native_smoke import reading_mark, require
from reader_ui_smoke import Session, clickCaption


def fingerprints(rows, folder):
    return [hashlib.sha256((folder / row['content_file']).read_bytes()).hexdigest() for row in rows]


def settings(session):
    session.send(b'\x1bOQ')
    session.wait(lambda t: 'Menu / Tab focus' in t and 'Settings' in t, 'menu')
    session.send(b'\x1b[B\r')
    session.wait(lambda t: 'Settings' in t and 'Appearance' in t, 'settings')
    for _ in range(30):
        if 'Formula:' in session.text() and 'Labels:' in session.text():
            session.capture('font-controls')
            return
        session.send(b'\x1b[B')
        session.idle()
    raise AssertionError('Arrow navigation did not reveal both font controls')


def close_settings(session, visible='GRAPHICS_BEGIN'):
    session.send(b'\x1b\x1b')
    session.wait(lambda t: 'Settings' not in t and visible in t, 'back-to-book')


def wait_fresh_sixel(session, offset, label):
    # Read output emitted after the setting was changed, before any resize.
    session.wait(lambda t: re.search(rb'\x1bP[0-9;]*q.*?\x1b\\',
                                     bytes(session.child.raw[offset:]), re.S) is not None,
                 label)



def fresh_capture(session, label):
    # A geometry round-trip forces a fresh screen rather than collecting old
    # raster placements retained in the cumulative terminal output.
    session.resize(49, 40)
    session.wait(lambda t: 'GRAPHICS_END' in t and 'Loading' not in t, label + '-resize')
    offset = len(session.child.raw)
    session.resize(48, 40)
    session.wait(lambda t: 'GRAPHICS_END' in t and 'Loading' not in t, label + '-ready')
    return capture_graphics(session, label, since=offset)


def run(args, evidence):
    book = evidence / 'fonts.md'
    book.write_text(DOCUMENT + '\n' + ''.join(f'Filler paragraph {i:03d} for scrolling.\n\n' for i in range(60)) + 'FONT_BOTTOM\n', encoding='utf-8')
    cases = []
    for theme in ('dark', 'light'):
        state = evidence / ('state-' + theme)
        state.mkdir()
        with Session(args, evidence, 'fonts-' + theme, book, columns=48, rows=40, theme=theme, state=state) as s:
            s.wait(lambda t: 'GRAPHICS_END' in t, 'initial')
            before_mark = reading_mark(s.text())
            before = fingerprints(fresh_capture(s, 'serif'), s.folder)
            require(len(before) == 2, 'Expected formula and diagram')
            settings(s)
            clickCaption(s, '[ Formula: Noto Serif ]')
            s.wait(lambda t: '[ Formula: Noto Sans ]' in t, 'formula-sans')
            offset = len(s.child.raw)
            close_settings(s)
            wait_fresh_sixel(s, offset, 'formula-repaint-before-resize')
            s.wait(lambda t: reading_mark(t) == before_mark, 'formula-position')
            formula = fingerprints(fresh_capture(s, 'formula-sans'), s.folder)
            require(formula[0] != before[0] and formula[1] == before[1], 'Formula choice was not independent')
            settings(s)
            clickCaption(s, '[ Labels: Noto Serif ]')
            s.wait(lambda t: '[ Labels: Noto Sans ]' in t, 'labels-sans')
            clickCaption(s, '[ Labels: Noto Sans ]')
            s.wait(lambda t: '[ Labels: Noto Sans Mono ]' in t, 'labels-mono')
            offset = len(s.child.raw)
            close_settings(s)
            wait_fresh_sixel(s, offset, 'labels-repaint-before-resize')
            s.wait(lambda t: reading_mark(t) == before_mark, 'label-position')
            labels = fingerprints(fresh_capture(s, 'labels-mono'), s.folder)
            require(labels[0] == formula[0] and labels[1] != formula[1], 'Label choice was not independent')
            saved = ET.parse(state / 'view-options.xml').getroot()
            require(saved.get('formula-font') == 'sans' and saved.get('label-font') == 'mono', 'Fonts not persisted')
            s.send(b'\x1b[F')
            s.wait(lambda t: 'FONT_BOTTOM' in t and reading_mark(t) != before_mark, 'end')
            end_mark = reading_mark(s.text())
            settings(s)
            clickCaption(s, '[ Formula: Noto Sans ]')
            s.wait(lambda t: '[ Formula: Noto Sans Mono ]' in t, 'formula-mono-at-end')
            clickCaption(s, '[ Formula: Noto Sans Mono ]')
            s.wait(lambda t: '[ Formula: Noto Serif ]' in t, 'formula-serif-at-end')
            clickCaption(s, '[ Formula: Noto Serif ]')
            s.wait(lambda t: '[ Formula: Noto Sans ]' in t, 'formula-restored-at-end')
            close_settings(s, 'FONT_BOTTOM')
            s.wait(lambda t: reading_mark(t) == end_mark, 'nonzero-position-preserved')
            s.send(b'\x1b[H')
            s.wait(lambda t: reading_mark(t) == before_mark, 'home')
            s.resize(32, 40)
            s.wait(lambda t: 'GRAPHICS_END' in t and 'Loading' not in t, 'narrow')
            narrow = capture_graphics(s, 'narrow')
            require(all(row['content_width'] <= 320 for row in narrow), 'Graphic exceeds narrow terminal')
            s.resize(48, 40)
            s.wait(lambda t: 'GRAPHICS_END' in t and 'Loading' not in t, 'restored')
        with Session(args, evidence, 'restart-' + theme, book, columns=48, rows=40, theme=theme, state=state) as s:
            s.wait(lambda t: 'GRAPHICS_END' in t, 'restart')
            restart = fingerprints(fresh_capture(s, 'restart'), s.folder)
            require(restart == labels, 'Restart did not restore both font faces')
        cases.append({'theme': theme, 'before': before, 'formula': formula, 'labels': labels, 'restart': restart})
    return cases


def narrow_settings(args, evidence):
    book = evidence / 'narrow-settings.md'
    book.write_text(DOCUMENT, encoding='utf-8')
    cases = []
    for theme in ('dark', 'light'):
        state = evidence / ('narrow-settings-state-' + theme)
        state.mkdir()
        (state / 'view-options.xml').write_text(
            '<document-view version="3" source-line-numbers="false" reading-focus-marker="false" '
            'reading-width="column" source-width="full-width" formula-font="mono" label-font="mono"/>',
            encoding='utf-8')
        with Session(args, evidence, 'narrow-settings-' + theme, book, columns=32, rows=24,
                     theme=theme, state=state) as session:
            session.wait(lambda t: 'GRAPHICS_BEGIN' in t, 'narrow-settings-book')
            settings(session)
            text = session.text()
            require('[ Formula: Noto Sans Mono ]' in text, 'Formula button is clipped at 32 columns')
            require('[ Labels: Noto Sans Mono ]' in text, 'Labels button is clipped at 32 columns')
            session.capture('complete-captions')
        cases.append({'theme': theme, 'columns': 32, 'rows': 24, 'captions_complete': True})
    return cases


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Reader executable with native math and diagrams.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New directory for captures and result.json.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing Windows ConPTY runtime (optional).')
    parser.add_argument('--scenario', choices=('all', 'fonts', 'narrow-settings'), default='all',
                        help='Run all checks (default), font rendering/persistence, or 32-column settings only.')
    args = parser.parse_args()
    args.evidence_dir.mkdir(parents=True, exist_ok=False)
    try:
        executable_sha = hashlib.sha256(args.exe.read_bytes()).hexdigest()
        cases = []
        if args.scenario in ('all', 'fonts'):
            cases.extend(run(args, args.evidence_dir))
        if args.scenario in ('all', 'narrow-settings'):
            cases.extend(narrow_settings(args, args.evidence_dir))
        require(hashlib.sha256(args.exe.read_bytes()).hexdigest() == executable_sha, 'Executable changed during capture')
        result = {'passed': True, 'physical_pixels_verified': False, 'executable_sha256': executable_sha, 'fixture_sha256': hashlib.sha256((args.evidence_dir / ('fonts.md' if args.scenario != 'narrow-settings' else 'narrow-settings.md')).read_bytes()).hexdigest(), 'cases': cases}
    except Exception as error:
        result = {'passed': False, 'error': str(error)}
    (args.evidence_dir / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(result, indent=2))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
