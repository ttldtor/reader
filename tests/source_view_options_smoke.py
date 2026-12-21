# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check document view options using owned ConPTY/PTY sessions.

Run: python tests/source_view_options_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY
Optional --conpty-dll selects an existing Windows runtime. Creates original fixtures,
private state, VT and JSON evidence in a new directory; closes owned children and
never uses the clipboard. Transport frames do not prove physical pixel fidelity.
Exit 0: pass/help; 1: assertion, runtime or I/O error; 2: invalid arguments.
--help requires no executable and writes nothing.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
from native_smoke import require, synthetic_graphics_profile
from reader_ui_smoke import Session, clickCaption
from markdown_layout_smoke import digest
from markdown_source_smoke import TOGGLE, activate, ready, token_style
from two_page_smoke import choose_layout


def source_byte(text):
    match = re.search(r'(?:Markdown|Source)\s*\|\s*byte\s+(\d+)\s*/', text)
    return int(match.group(1)) if match else None


def marker(text):
    return any(re.match(r'^[\s│┃║]*>\s', row) for row in text.splitlines())


def settings_toggle(session, caption, status):
    label = re.sub(r'[^A-Za-z0-9_-]+', '-', status)
    activate(session, 'Settings', 'settings-menu-' + label)
    session.wait(lambda t: 'Settings' in t and '[ Close ]' in t, label + '-settings-open')
    for _ in range(8):
        if caption in session.text():
            break
        session.send(b'\x1b[6~')
        session.idle()
    require(caption in session.text(), 'Settings option unavailable: ' + caption)
    clickCaption(session, caption)
    session.wait(lambda t: status in t, 'settings-' + label)
    session.send(b'\x1b')
    session.wait(lambda t: '[ Close ]' not in t, label + '-settings-dismissed')
    if 'Menu / Tab focus' in session.text():
        session.send(b'\x1b')
        session.idle()


def check_saved(state, lines, focus):
    root = ET.parse(state / 'view-options.xml').getroot()
    require(root.tag == 'document-view' and root.get('version') in ('1', '2'), 'Invalid view preference root')
    require(root.get('source-line-numbers') == str(lines).lower(), 'Line-number preference not saved')
    require(root.get('reading-focus-marker') == str(focus).lower(), 'Focus-marker preference not saved')


def run(args, evidence, checks):
    book = evidence / 'view-options.md'
    book.write_text('# Original header\n\nLONG_BEGIN' + 'x' * 130 + 'LONG_END\n\n'
                    '```cpp\nreturn 42;\n// CPP_COMMENT\n```\n\n' +
                    ''.join(f'PARAGRAPH_{i:03d} original reading text.\n\n' for i in range(50)), encoding='utf-8')
    original = digest(book)
    for theme in (('light', 'dark') if args.theme == 'both' else (args.theme,)):
        state = evidence / ('state-' + theme)
        state.mkdir()
        with Session(args, evidence, 'view-' + theme, book, columns=200, rows=52, theme=theme, state=state) as session:
            text = session.wait(lambda t: ready(t, False) and 'Original header' in t, 'reading-default')
            require(not marker(text), 'Focus marker must default off')
            require(not (state / 'view-options.xml').exists(), 'Default reading unexpectedly created view options')
            session.send(TOGGLE)
            text = session.wait(lambda t: ready(t, True) and 'LONG_END' in t and 'CPP_COMMENT' in t, 'source-default')
            row = next(row for row in text.splitlines() if 'LONG_BEGIN' in row)
            require('LONG_END' in row and row.index('LONG_BEGIN') < 10, 'Source does not use wide viewport')
            require(not re.search(r'\b3\s+LONG_BEGIN', row), 'Line numbers must default off')
            anchor = source_byte(text)
            require(anchor is not None, 'Source byte position unavailable')
            screen = session.capture('source-syntax')
            require(token_style(screen, 'return 42') != token_style(screen, 'CPP_COMMENT'), 'C++ syntax colors missing')
            settings_toggle(session, 'Toggle source line numbers', 'Source line numbers: On')
            text = session.wait(lambda t: ready(t, True) and 'LONG_BEGIN' in t, 'source-numbered')
            numbered = next(row for row in text.splitlines() if 'LONG_BEGIN' in row)
            require(source_byte(text) == anchor and re.search(r'\b3\s+LONG_BEGIN', numbered), 'Number toggle lost anchor or physical line number')
            require(numbered.index('LONG_BEGIN') > row.index('LONG_BEGIN'), 'Number gutter did not shift content')
            check_saved(state, True, False)
            session.resize(48, 28)
            text = session.wait(lambda t: ready(t, True) and 'LONG_END' in t, 'source-narrow')
            require(source_byte(text) == anchor and 'LONG_BEGIN' in text, 'Narrow resize lost source anchor or line')
            session.resize(200, 52)
            text = session.wait(lambda t: ready(t, True) and any('LONG_BEGIN' in row and 'LONG_END' in row for row in t.splitlines()), 'source-wide-restored')
            require(source_byte(text) == anchor, 'Wide resize lost source anchor')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, False), 'reading-restored')
            choose_layout(session, state, 'Two pages')
            session.send(TOGGLE)
            text = session.wait(lambda t: ready(t, True) and 'LONG_END' in t, 'source-with-two-page-reading')
            require(any('LONG_BEGIN' in row and 'LONG_END' in row for row in text.splitlines()), 'Source inherited two-page width')
            session.send(TOGGLE)
            text = session.wait(lambda t: ready(t, False), 'reading-before-marker')
            require(not marker(text), 'Focus marker unexpectedly enabled')
            settings_toggle(session, 'Toggle reading focus marker', 'Reading focus marker: On')
            session.wait(lambda t: ready(t, False) and marker(t), 'reading-marker-on')
            check_saved(state, True, True)
            settings_toggle(session, 'Toggle reading focus marker', 'Reading focus marker: Off')
            session.wait(lambda t: ready(t, False) and not marker(t), 'reading-marker-off')
            session.send(b'\x1b[6~')
            session.idle()
            settings_toggle(session, 'Toggle reading focus marker', 'Reading focus marker: On')
            session.wait(lambda t: ready(t, False) and marker(t), 'reading-marker-on-again')
            check_saved(state, True, True)
            checks.extend(session.checks)
        with Session(args, evidence, 'restart-' + theme, book, columns=200, rows=52, theme=theme, state=state) as session:
            session.wait(lambda t: ready(t, False) and marker(t), 'restart-marker')
            session.send(TOGGLE)
            text = session.wait(lambda t: ready(t, True), 'restart-source')
            require(re.search(r'^[\s│┃║]*\d+\s+\S', text, re.MULTILINE), 'Source line numbers not restored')
            checks.extend(session.checks)
    require(digest(book) == original, 'Original fixture changed')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built native Reader executable.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New evidence directory; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing Windows ConPTY DLL; default system runtime.')
    parser.add_argument('--theme', choices=('both', 'light', 'dark'), default='both', help='Palette scope; default both.')
    args = parser.parse_args()
    evidence = args.evidence_dir.resolve()
    manifest = {'passed': False, 'theme': args.theme, 'checks': [], 'physical_pixels_verified': False,
                'host_capabilities': synthetic_graphics_profile()}
    try:
        evidence.mkdir(parents=True, exist_ok=False)
        manifest['executable_sha256'] = digest(args.exe.resolve())
        if args.conpty_dll:
            manifest['conpty_dll_sha256'] = digest(args.conpty_dll.resolve())
        run(args, evidence, manifest['checks'])
        manifest['passed'] = True
        print(f"Passed {len(manifest['checks'])} view-option observations.")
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

