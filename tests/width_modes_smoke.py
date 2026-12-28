# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check independent Reading and Source width modes through owned PTY sessions.

Run: python tests/width_modes_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY
--theme selects both palettes (default), light or dark. Optional --conpty-dll
selects a Windows runtime. Creates original fixtures, private state and VT/JSON
transport evidence in a new directory. Closes owned children; does not use the
clipboard. Transport frames do not establish physical pixel fidelity.
Exit 0: pass/help; 1: assertion/runtime/I/O failure; 2: invalid arguments.
--help needs no executable and writes nothing.
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
from native_smoke import require, synthetic_graphics_profile
from reader_ui_smoke import Session, clickCaption
from markdown_layout_smoke import digest
from markdown_source_smoke import TOGGLE, activate, ready, token_style
from source_view_options_smoke import source_byte
from two_page_smoke import choose_layout


def same_row(text):
    return any('READ_BEGIN' in row and 'READ_END' in row for row in text.splitlines())


def saved(state, reading, source):
    path = state / 'view-options.xml'
    if not path.exists():
        return False
    root = ET.parse(path).getroot()
    version = root.get('version')
    attributes = {'version', 'source-line-numbers', 'reading-focus-marker', 'reading-width', 'source-width'}
    if version == '3':
        attributes |= {'formula-font', 'label-font'}
        if any(root.get(name) not in ('serif', 'sans', 'mono') for name in ('formula-font', 'label-font')):
            return False
    return (root.tag == 'document-view' and version in ('2', '3') and set(root.attrib) == attributes and
            all(root.get(name) in ('true', 'false') for name in ('source-line-numbers', 'reading-focus-marker')) and
            root.get('reading-width') == reading and root.get('source-width') == source)


def select(session, state, caption, reading, source, label):
    from settings_panel_smoke import open_settings, select_setting, close_settings
    choices = {'Full reading width': ('Reading width', 'Full'), 'Reading column': ('Reading width', 'Column'),
               'Source column': ('Source width', 'Column'), 'Full source width': ('Source width', 'Full'),
               'Source without wrapping': ('Source width', 'No wrap')}
    open_settings(session, label + '-open')
    select_setting(session, *choices[caption], label=label + '-setting')
    session.wait(lambda t: saved(state, reading, source), label + '-saved')
    close_settings(session, label + '-closed')
    session.send(b'\x1b')
    session.idle()


def run(args, evidence, checks):
    book = evidence / 'width-modes.md'
    book.write_text('# Width fixture\n\nREAD_BEGIN' + 'a' * 130 + 'READ_END\n\n'
                    '```cpp\nreturn 42;\n// CPP_COMMENT\n```\n\n' +
                    ''.join(f'PARA_{i:03d} ' + 'original paragraph content ' * 6 + '\n\n' for i in range(120)),
                    encoding='utf-8')
    original = digest(book)
    for theme in (('light', 'dark') if args.theme == 'both' else (args.theme,)):
        state = evidence / ('state-' + theme)
        state.mkdir()
        with Session(args, evidence, 'width-' + theme, book, columns=200, rows=52, theme=theme, state=state) as session:
            text = session.wait(lambda t: ready(t, False) and 'READ_BEGIN' in t and 'READ_END' in t, 'reading-column')
            row = next(row for row in text.splitlines() if 'READ_BEGIN' in row)
            require(not same_row(text) and row.index('READ_BEGIN') > 10, 'Reading column did not wrap and center')
            select(session, state, 'Full reading width', 'full-width', 'full-width', 'reading-full')
            text = session.wait(lambda t: ready(t, False) and same_row(t), 'reading-full-frame')
            require(next(row for row in text.splitlines() if 'READ_BEGIN' in row).index('READ_BEGIN') < 10,
                    'Full reading width did not use the pane')
            select(session, state, 'Reading column', 'column', 'full-width', 'reading-column-selected')
            session.wait(lambda t: ready(t, False) and 'READ_BEGIN' in t and 'READ_END' in t and not same_row(t), 'reading-column-selected-frame')
            select(session, state, 'Full reading width', 'full-width', 'full-width', 'reading-full-selected')
            session.wait(lambda t: ready(t, False) and same_row(t), 'reading-full-selected-frame')
            choose_layout(session, state, 'Two pages')
            text = session.wait(lambda t: ready(t, False) and 'PARA_' in t, 'reading-two-pages')
            paragraph_positions = [match.start() for row in text.splitlines() for match in re.finditer('PARA_', row)]
            require(any(x < 100 for x in paragraph_positions) and any(x >= 100 for x in paragraph_positions),
                    'Two-page reading did not show both columns')
            require(ET.parse(state / 'layout-selection.xml').getroot().get('mode') == 'two-pages', 'Two-page selection lost')
            session.send(TOGGLE)
            text = session.wait(lambda t: ready(t, True) and same_row(t) and 'CPP_COMMENT' in t, 'source-full')
            anchor = source_byte(text)
            require(anchor is not None, 'Source byte anchor unavailable')
            screen = session.capture('source-syntax')
            require(token_style(screen, 'return 42') != token_style(screen, 'CPP_COMMENT'), 'Source syntax colors missing')
            select(session, state, 'Source column', 'full-width', 'column', 'source-column')
            text = session.wait(lambda t: ready(t, True) and 'READ_BEGIN' in t and 'READ_END' in t and not same_row(t), 'source-column-frame')
            require(source_byte(text) == anchor, 'Source column change lost byte anchor')
            select(session, state, 'Full source width', 'full-width', 'full-width', 'source-full-again')
            text = session.wait(lambda t: ready(t, True) and same_row(t), 'source-full-frame')
            require(source_byte(text) == anchor, 'Source full-width change lost byte anchor')
            select(session, state, 'Source without wrapping', 'full-width', 'no-wrap', 'source-nowrap')
            session.resize(48, 28)
            text = session.wait(lambda t: ready(t, True) and 'READ_BEGIN' in t and 'READ_END' not in t, 'source-nowrap-narrow')
            require(source_byte(text) == anchor, 'Narrow resize lost byte anchor')
            session.send(b'\x1b[C' * 140)
            text = session.wait(lambda t: 'READ_END' in t, 'source-scroll-right')
            require(source_byte(text) == anchor, 'Horizontal scroll lost byte anchor')
            session.send(b'\x1b[D' * 140)
            session.wait(lambda t: 'READ_BEGIN' in t, 'source-scroll-left')
            session.resize(200, 52)
            text = session.wait(lambda t: ready(t, True) and same_row(t), 'source-wide-restored')
            require(source_byte(text) == anchor, 'Wide resize lost byte anchor')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, False), 'reading-restored')
            require(saved(state, 'full-width', 'no-wrap'), 'Independent widths were not persisted')
            checks.extend(session.checks)
        with Session(args, evidence, 'restart-' + theme, book, columns=200, rows=52, theme=theme, state=state) as session:
            session.wait(lambda t: ready(t, False) and 'PARA_' in t, 'restart-reading')
            require(saved(state, 'full-width', 'no-wrap'), 'Widths not restored')
            require(ET.parse(state / 'layout-selection.xml').getroot().get('mode') == 'two-pages', 'Reading layout not restored')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, True), 'restart-source')
            checks.extend(session.checks)
    require(digest(book) == original, 'Original fixture changed')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built native Reader executable.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New evidence directory; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing Windows ConPTY DLL; default system runtime.')
    parser.add_argument('--theme', choices=('both', 'light', 'dark'), default='both', help='Palettes to check; default both.')
    args = parser.parse_args()
    evidence = args.evidence_dir.resolve()
    manifest = {'passed': False, 'checks': [], 'physical_pixels_verified': False,
                'host_capabilities': synthetic_graphics_profile()}
    try:
        evidence.mkdir(parents=True, exist_ok=False)
        manifest['executable_sha256'] = digest(args.exe.resolve())
        if args.conpty_dll:
            manifest['conpty_dll_sha256'] = digest(args.conpty_dll.resolve())
        run(args, evidence, manifest['checks'])
        manifest['passed'] = True
        print(f"Passed {len(manifest['checks'])} width-mode observations.")
    except Exception as error:
        manifest['error'] = f'{type(error).__name__}: {error}'
        print(manifest['error'], file=sys.stderr)
        return 1
    finally:
        if evidence.is_dir() and 'executable_sha256' in manifest:
            (evidence / 'summary.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
