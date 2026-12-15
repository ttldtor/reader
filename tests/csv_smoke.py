# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Bounded CSV/TSV Reader checks through hidden Windows ConPTY or Linux PTY.
Run: python tests/csv_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Requires Python3 and a built Reader with a compatible SDK. Creates original
fixtures and VT/text/color/JSON evidence in a new directory. Starts and closes
only owned hidden children. Generates then removes one valid 160 MiB CSV to check
initial table/text viewing under --memory-mib 128, without scanning for a global row total.
--conpty-dll optionally selects an existing Windows runtime; default: system.
Exit: 0 pass/help, 1 assertion/runtime/I/O failure, 2 invalid arguments.
Transport captures do not establish physical terminal pixel fidelity or RSS.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True
from native_smoke import require, synthetic_graphics_profile
from reader_ui_smoke import Session, clickCaption, menuAction, openBook


def scenarios(args, evidence):
    checks = []
    records = evidence / 'records.csv'
    records.write_bytes(''.join(f'ROW{index},"quoted\ncell",=literal\r\n' for index in range(70)).encode('utf-8'))
    plain = evidence / 'plain.txt'
    plain.write_text('PLAIN-VIEW\n', encoding='utf-8')
    for theme in ['light', 'dark']:
        with Session(args, evidence, 'windows-' + theme, records, columns=112, rows=30, theme=theme) as session:
            session.wait(lambda t: 'ROW0' in t and 'unknown total' in t and 'Loading' not in t, 'first-window')
            menuAction(session, 'Next page', 'csv-menu-next-page')
            session.wait(lambda t: 'ROW64' in t and '/ 70' in t and 'Loading' not in t, 'final-window')
            session.send(b'\x1b[5~')
            session.wait(lambda t: 'ROW0' in t and 'Loading' not in t, 'previous-window')
            menuAction(session, 'Settings', 'literal-settings-menu')
            session.wait(lambda t: 'Theme: ' in t and '[ Close ]' in t, 'literal-settings-open')
            session.send(b'\x1b[6~')
            session.wait(lambda t: 'Reading options' in t, 'literal-settings-scroll')
            require('[ View as text' not in session.text(), 'Settings duplicates the Menu view command')
            session.send(b'\x1b')
            session.wait(lambda t: 'Theme: ' not in t, 'literal-settings-close')
            session.send(b'\x1b')
            session.wait(lambda t: 'Menu / Tab focus' not in t, 'literal-menu-close')
            session.send(b'\x1b[1;2S')
            session.wait(lambda t: 'ROW0,"quoted' in t and 'cell",=literal' in t and 'Prev window' not in t,
                         'literal-csv-quotes-and-lines')
            session.resize(48, 20)
            session.wait(lambda t: 'ROW0,"quoted' in t and 'Prev window' not in t, 'literal-csv-narrow')
            session.send(b'\x1b[1;2S')
            session.wait(lambda t: 'ROW0' in t and 'unknown total' in t and 'Loading' not in t,
                         'table-view-roundtrip')
            session.resize(112, 30)
            session.wait(lambda t: 'ROW0' in t and 'Column 3' in t, 'table-view-wide-again')
            require('Retry' not in session.text() and 'Prev window' not in session.text() and
                    'Up/Down record' not in session.text() and 'Columns' not in session.text(),
                    'An idle, fully visible table retained duplicate or unnecessary controls')
            clickCaption(session, 'ROW1')
            session.wait(lambda t: 'R2 C1' in t, 'mouse-details')
            session.resize(48, 20)
            session.wait(lambda t: 'R2 C1' in t and 'Reader:' not in t, 'narrow-preserves-record')
            openBook(session, plain, 'open-normal-text')
            session.wait(lambda t: 'PLAIN-VIEW' in t and 'Prev window' not in t, 'normal-text-view')
            session.send(b'\x1b[1;2S')
            session.idle()
            session.capture('ordinary-text-ignores-view-toggle')
            require('PLAIN-VIEW' in session.text() and 'Reader:' not in session.text(),
                    'Table/text toggle must not disturb another format')
            session.send(b'\x1bOQ')
            session.wait(lambda t: 'Menu / Tab focus' in t, 'ordinary-text-menu')
            require('View as text' not in session.text() and 'View as table' not in session.text(),
                    'Delimited view command must be hidden for ordinary text')
            session.send(b'\x1b')
            session.wait(lambda t: 'Menu / Tab focus' not in t, 'ordinary-text-menu-close')
            openBook(session, records, 'open-csv-again')
            session.wait(lambda t: 'ROW0' in t and 'unknown total' in t and 'Loading' not in t, 'dialog-csv-view')
            checks += session.checks

    columns = evidence / 'columns.tsv'
    complete = 'FULL-' + 'x' * 5000 + '-TAIL'
    columns.write_text('\t'.join([f'C{index + 1}' for index in range(69)] + [complete]), encoding='utf-8')
    for theme in ['light', 'dark']:
        with Session(args, evidence, 'columns-' + theme, columns, columns=112, rows=30, theme=theme) as session:
            session.wait(lambda t: 'C1' in t and 'Loading' not in t, 'tsv-first')
            session.send(b'\x1b[C' * 69)
            session.wait(lambda t: 'R1 C70' in t and 'FULL-' in t, 'column-after-64')
            session.send(b']' * 300)
            session.wait(lambda t: 'R1 C70' in t and '-TAIL' in t, 'complete-cell-tail')
            checks += session.checks

    unicode = evidence / 'unicode.csv'
    unicode.write_bytes(b'\xff\xfe' + 'я,ю\r\n'.encode('utf-16-le'))
    with Session(args, evidence, 'utf16', unicode, theme='dark') as session:
        session.wait(lambda t: 'я' in t and 'ю' in t and 'Loading' not in t, 'utf16-bom')
        checks += session.checks

    legacy = evidence / 'legacy.csv'
    legacy.write_bytes('я,ю\r\nстрока,два\r\n'.encode('cp1251'))
    with Session(args, evidence, 'encoding-choice', legacy, theme='dark') as session:
        session.wait(lambda t: 'Cannot strictly decode CSV source bytes' in t, 'strict-auto-reports-legacy')
        session.send(b'\x1be')
        session.wait(lambda t: 'Text encoding' in t and 'Windows-1251 (Cyrillic)' in t, 'encoding-chooser')
        clickCaption(session, 'Windows-1251 (Cyrillic)')
        session.wait(lambda t: 'я' in t and 'строка' in t and 'Loading' not in t and 'Text encoding' not in t,
                     'explicit-windows-1251-table')
        clickCaption(session, 'строка')
        session.wait(lambda t: 'R2 C1' in t, 'encoding-selected-second-row')
        session.send(b'\x1be')
        session.wait(lambda t: 'Text encoding' in t and 'Windows-1251 (Cyrillic)' in t, 'encoding-chooser-again')
        clickCaption(session, 'Windows-1251 (Cyrillic)')
        session.wait(lambda t: 'Text encoding' not in t and 'R2 C1' in t, 'same-encoding-keeps-row')
        menuAction(session, 'View as text', 'legacy-literal-menu')
        session.wait(lambda t: 'я,ю' in t and 'строка,два' in t and 'Prev window' not in t,
                     'legacy-literal-preserves-codec')
        session.send(b'\x1be')
        session.wait(lambda t: 'Text encoding' in t, 'legacy-literal-encoding-menu')
        clickCaption(session, 'Windows-1252 (Western)')
        session.wait(lambda t: 'Text encoding' not in t and 'ÿ,þ' in t and 'Prev window' not in t,
                     'different-encoding-reopen-retains-literal-view')
        session.send(b'\x1be')
        session.wait(lambda t: 'Text encoding' in t, 'legacy-literal-encoding-restore-menu')
        clickCaption(session, 'Windows-1251 (Cyrillic)')
        session.wait(lambda t: 'Text encoding' not in t and 'строка,два' in t and 'Prev window' not in t,
                     'legacy-literal-encoding-restored')
        menuAction(session, 'View as table', 'legacy-table-menu')
        session.wait(lambda t: 'строка' in t and 'Column 2' in t and 'Loading' not in t,
                     'legacy-table-roundtrip-preserves-codec')
        checks += session.checks

    malformed = evidence / 'malformed.tsv'
    malformed.write_text('RAW\t"unterminated\n', encoding='utf-8')
    with Session(args, evidence, 'malformed-literal', malformed, theme='dark') as session:
        session.wait(lambda t: 'unterminated quoted field' in t, 'malformed-table-diagnostic')
        menuAction(session, 'View as text', 'malformed-literal-menu')
        session.wait(lambda t: 'RAW' in t and '"unterminated' in t and 'Prev window' not in t,
                     'malformed-tsv-readable-as-text')
        checks += session.checks

    sample = evidence / 'example.csv'
    sample.write_text('Name,Comment,Formula\nAlice,"Quoted, complete cell",=literal\nБорис,"Two\nlines",42\n',
                      encoding='utf-8')
    for theme in ['light', 'dark']:
        with Session(args, evidence, 'controls-' + theme, sample, columns=112, rows=30, theme=theme) as session:
            session.wait(lambda t: 'Quoted, complete cell' in t and 'Cell R1 C1' in t and 'Loading' not in t,
                         'tidy-full-width-table')
            require(all(caption not in session.text() for caption in
                        ['Retry', 'Cancel', 'Prev window', 'Next window', 'Up/Down record', 'Columns']),
                    'Idle small table retained redundant controls')
            clickCaption(session, 'Alice')
            session.wait(lambda t: 'Cell R2 C1' in t, 'tidy-selected-record')
            session.resize(48, 20)
            session.wait(lambda t: 'Columns' in t and 'Cell R2 C1' in t, 'narrow-column-pager')
            clickCaption(session, '[ > ]')
            session.wait(lambda t: 'Column 3' in t and 'Cell R2 C3' in t, 'mouse-last-column-page')
            require('Column 4' not in session.text(), 'Column page invented a fourth source column')
            session.resize(112, 30)
            session.wait(lambda t: 'Columns' not in t and 'Column 1' in t, 'wide-hides-column-pager')
            session.send(b'\x1b[B')
            session.wait(lambda t: 'Cell R3 C3' in t, 'hidden-pager-restores-reading-focus')
            session.send(b'\x1b[1;2S')
            session.wait(lambda t: 'Name,Comment,Formula' in t and 'Cell R' not in t, 'shift-f4-literal')
            session.send(b'\x1b[1;2S')
            session.wait(lambda t: 'Cell R1 C1' in t and 'Quoted, complete cell' in t, 'shift-f4-table')
            checks += session.checks

    fragments = evidence / 'fragments.csv'
    fragments.write_text('FRAG-' + 'x' * 30 + '-END\nshort\n', encoding='utf-8')
    with Session(args, evidence, 'fragment-focus', fragments, columns=48, rows=20, theme='dark') as session:
        session.wait(lambda t: 'Cell R1 C1' in t and '[ > ]' in t, 'long-cell-fragment-controls')
        clickCaption(session, '[ > ]')
        session.wait(lambda t: '-END' in t and '100%' in t, 'mouse-cell-final-fragment')
        session.resize(112, 30)
        session.wait(lambda t: 'Cell R1 C1' in t and '[ < ]' in t, 'wider-cell-retains-fragment-position')
        clickCaption(session, '[ < ]')
        session.wait(lambda t: 'FRAG-' in t and '-END' in t and '[ < ]' not in t and '[ > ]' not in t,
                     'whole-cell-retires-focused-fragment-controls')
        session.send(b'\x1b[B')
        session.wait(lambda t: 'Cell R2 C1' in t, 'hidden-fragment-controls-restore-reading-focus')
        checks += session.checks

    large = evidence / 'large.csv'
    chunk = (b'large,' + b'L' * 73 + b'\n') * 8192
    try:
        with large.open('wb') as output:
            for _ in range(256):
                output.write(chunk)
        require(large.stat().st_size == 160 * 1024 * 1024, 'Valid repeated CSV fixture size differs')
        with Session(args, evidence, 'large', large, theme='dark', extra_args=['--memory-mib', '128']) as session:
            session.wait(lambda t: 'large' in t and 'unknown total' in t and 'Loading' not in t, '160mib-first-window')
            menuAction(session, 'View as text', '160mib-literal-menu')
            session.wait(lambda t: 'large,' in t and 'Prev window' not in t, '160mib-literal-first-screen')
            session.send(b'\x1b[6~')
            session.wait(lambda t: 'large,' in t and re.search(r'\| byte [1-9][0-9]* / 167772160', t) and
                         'Prev window' not in t,
                         '160mib-literal-next-page')
            menuAction(session, 'View as table', '160mib-table-menu')
            session.wait(lambda t: 'unknown total' in t and 'Cell R' in t and 'Loading' not in t,
                         '160mib-table-roundtrip')
            checks += session.checks
    finally:
        if large.exists():
            large.unlink()
    return checks


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built Reader executable; no default.')
    parser.add_argument('--evidence-dir', type=Path, required=True,
                        help='New directory for fixtures, captures and summary; must not exist; no default.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing Windows ConPTY runtime; default: system runtime.')
    args = parser.parse_args()
    try:
        evidence = args.evidence_dir.resolve()
        evidence.mkdir(parents=True, exist_ok=False)
        checks = scenarios(args, evidence)
        (evidence / 'summary.json').write_text(json.dumps({
            'passed': True, 'checks': checks, 'physical_pixels_verified': False,
            'rss_measured': False, 'large_fixture_bytes': 160 * 1024 * 1024,
            'host_capabilities': synthetic_graphics_profile(),
        }, indent=2) + '\n')
        print(f'Passed {len(checks)} native CSV/TSV observations.')
        return 0
    except Exception as error:
        print(f'{type(error).__name__}: {error}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
