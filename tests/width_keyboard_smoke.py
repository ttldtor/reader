# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check width shortcuts and Settings keyboard focus in private PTY sessions.

Run: python tests/width_keyboard_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY
--theme selects both palettes (default), light or dark. Optional --conpty-dll
selects a Windows runtime. Creates original fixtures, private state and VT/JSON
evidence in a new directory; closes owned children and preserves the clipboard.
Transport frames do not establish physical pixel fidelity.
Exit 0: pass/help; 1: assertion/runtime/I/O failure; 2: invalid arguments.
--help needs no executable and writes nothing.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

sys.dont_write_bytecode = True
from native_smoke import require, synthetic_graphics_profile
from reader_ui_smoke import Session, clickCaption
from markdown_layout_smoke import TABLE, digest
from markdown_source_smoke import TOGGLE, activate, ready
from source_view_options_smoke import source_byte
from width_modes_smoke import saved

WIDTH = b'\x1b[15;2~'
UP = b'\x1b[A'
DOWN = b'\x1b[B'
ENTER = b'\r'


def pages(state, mode):
    path = state / 'layout-selection.xml'
    if not path.exists():
        return False
    root = ET.parse(path).getroot()
    return root.get('version') == '1' and root.get('mode') == mode


def select_visible(session, caption):
    from settings_panel_smoke import select_setting
    choices = {'One page': ('Pages', 'One'), 'Reading column': ('Reading width', 'Column'),
               'Source column': ('Source width', 'Column')}
    select_setting(session, *choices[caption], label='settings-select-' + caption.replace(' ', '-'))


def run(args, evidence, checks):
    book = evidence / 'width-keyboard.md'
    book.write_text(TABLE + '\n\n' + ''.join(
        f'PARA_{i:03d} original paragraph content for navigation.\n\n' for i in range(100)), encoding='utf-8')
    original = digest(book)
    for theme in (('light', 'dark') if args.theme == 'both' else (args.theme,)):
        state = evidence / ('state-' + theme)
        state.mkdir()
        (state / 'layout-selection.xml').write_text('<reading-layout version="1" mode="two-pages"/>', encoding='utf-8')
        with Session(args, evidence, 'keyboard-' + theme, book, columns=200, rows=52, theme=theme, state=state) as session:
            session.wait(lambda t: ready(t, False), 'reading-ready')
            for label, reading in (('reading-full', 'full-width'), ('reading-column', 'column')):
                session.send(WIDTH)
                session.wait(lambda t: saved(state, reading, 'full-width'), label)
                require(pages(state, 'two-pages'), 'Reading shortcut changed page layout')
            session.send(TOGGLE)
            text = session.wait(lambda t: ready(t, True), 'source-ready')
            anchor = source_byte(text)
            require(anchor is not None, 'Source byte anchor unavailable')
            for label, source in (('source-nowrap', 'no-wrap'), ('source-column', 'column'),
                                  ('source-full', 'full-width')):
                session.send(WIDTH)
                text = session.wait(lambda t: ready(t, True) and saved(state, 'column', source), label)
                require(source_byte(text) == anchor, 'Source width shortcut changed byte anchor')
                require(pages(state, 'two-pages'), 'Source shortcut changed page layout')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, False), 'reading-restored')
            session.resize(48, 28)
            session.wait(lambda t: ready(t, False) and ' — ' not in t.splitlines()[0], 'reading-narrow')
            from settings_panel_smoke import open_settings, observe_settings, close_settings
            open_settings(session, 'settings-open')
            select_visible(session, 'One page')
            session.wait(lambda t: pages(state, 'one-page'), 'settings-one-page')
            select_visible(session, 'Reading column')
            session.wait(lambda t: saved(state, 'column', 'full-width'), 'settings-reading-column')
            session.send(UP)
            session.idle()
            require(pages(state, 'one-page') and saved(state, 'column', 'full-width'), 'Focus changed settings')
            session.send(ENTER)
            session.wait(lambda t: pages(state, 'two-pages'), 'settings-two-pages')
            session.send(DOWN)
            session.idle()
            observe_settings(session, 'settings-reading-focus', focused='Reading width')
            require(saved(state, 'column', 'full-width'), 'Arrow focus changed width')
            session.send(ENTER)
            session.wait(lambda t: saved(state, 'full-width', 'full-width'), 'settings-reading-full')
            require(pages(state, 'two-pages'), 'Reading width changed page layout')
            session.send(b'\t')
            session.idle()
            observe_settings(session, 'settings-tab-away', focused='Focus marker')
            session.send(b'\x1b[Z')
            session.idle()
            observe_settings(session, 'settings-shift-tab-focus', focused='Reading width')
            session.send(ENTER)
            session.wait(lambda t: saved(state, 'column', 'full-width'), 'settings-shift-tab')
            session.send(b'\x1b[Z')
            session.idle()
            observe_settings(session, 'settings-shift-tab-away', focused='Pages')
            session.send(b'\t')
            session.idle()
            observe_settings(session, 'settings-tab-focus', focused='Reading width')
            session.send(ENTER)
            session.wait(lambda t: saved(state, 'full-width', 'full-width'), 'settings-tab')
            select_visible(session, 'Source column')
            session.wait(lambda t: saved(state, 'full-width', 'column'), 'settings-source-column')
            session.send(b'\x1b[C')
            session.wait(lambda t: saved(state, 'full-width', 'full-width'), 'settings-source-full')
            session.send(DOWN)
            session.idle()
            observe_settings(session, 'settings-source-focus-away', focused='Line numbers')
            require(saved(state, 'full-width', 'full-width'), 'Source focus changed width')
            session.send(UP)
            session.idle()
            observe_settings(session, 'settings-source-focus-revealed', focused='Source width')
            session.send(ENTER)
            session.wait(lambda t: saved(state, 'full-width', 'no-wrap'), 'settings-source-nowrap')
            require(pages(state, 'two-pages'), 'Settings width changed page layout')
            close_settings(session, 'settings-closed')
            session.send(b'\x1b')
            session.wait(lambda t: 'Menu / Tab focus' not in t, 'menu-closed')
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
        print(f"Passed {len(manifest['checks'])} width-keyboard observations.")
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
