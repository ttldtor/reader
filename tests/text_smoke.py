# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Hidden plain-text Reader checks for Windows ConPTY or Linux PTY.
Run: python tests/text_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Creates original private text/state/VT/JSON fixtures; no GUI or user reading state.
Checks encodings, literal indentation, text search and policy-separated bookmarks.
Exit 0 pass/help, 1 assertion/runtime failure, 2 invalid arguments. New evidence
folder required; --conpty-dll optionally selects an existing Windows runtime.
"""
from __future__ import annotations
import argparse
import json
import os
from pathlib import Path
import sys
sys.dont_write_bytecode = True
from native_smoke import synthetic_graphics_profile


def run(args):
    from native_smoke import require, reading_mark
    if os.name == 'nt':
        from native_smoke import ConPty
    else:
        from posix_smoke import PtyReader
    ev = args.evidence_dir.resolve()
    ev.mkdir(parents=True, exist_ok=False)
    book = ev / 'текст.txt'
    text = 'OPENING TEXT\nNEXT SOURCE LINE\n\n    keep spaces\nNEXT\n\n'
    text += ''.join('Paragraph ' + str(index) + ' ordinary text.\nA continuation.\n\n' for index in range(45))
    text += 'TARGET needle appears here.\n\nLAST TEXT\n'
    book.write_text(text, encoding='utf-8')
    cp = ev / 'кириллица.txt'
    cp.write_bytes('Привет, Ёж! № 42 €'.encode('cp1251'))
    utf16 = ev / 'utf16.txt'
    utf16.write_bytes(b'\xfe\xff' + 'UNICODE Привет 🕮'.encode('utf-16be'))
    state = ev / 'state'
    checks = []

    def session(name, source, flags, operation):
        folder = ev / name
        folder.mkdir()
        command = [args.exe.resolve(), '--cell-size', '10x20', '--columns', '40', *flags, source]
        child = None
        try:
            if os.name == 'nt':
                child = ConPty(command, 100, 24, conpty_dll=args.conpty_dll)
                screen = child.text
            else:
                child = PtyReader(command, columns=100, rows=24)
                screen = child.screen.text
            def wait(predicate, label):
                child.wait(predicate, label)
                child.settle()
                (folder / (label + '.txt')).write_text(screen(), encoding='utf-8')
            result = operation(child, screen, wait)
            child.send(b'\x1b[21~')
            code = child.exit()
            require(code in (None, 0), 'Reader text exit failed')
            child.close()
            require(not child.forced, 'Reader text required forced teardown')
            checks.append(name)
            return result
        finally:
            if child:
                (folder / 'session.vt').write_bytes(child.raw)
                (folder / 'final.txt').write_text(screen(), encoding='utf-8')
                child.close()

    def first(child, screen, wait):
        wait(lambda t: 'OPENING TEXT' in t and reading_mark(t) == (1, 0), 'initial')
        child.send(b'\x06needle')
        wait(lambda t: 'TARGET' in t and '1 of 1' in t and reading_mark(t) > (1, 0), 'search')
        child.send(b'\x1b')
        wait(lambda t: 'OPENING TEXT' in t and reading_mark(t) == (1, 0), 'cancel')
        child.send(b'\x1b[F')
        wait(lambda t: 'LAST TEXT' in t and reading_mark(t) > (1, 0), 'end')
        return reading_mark(screen())
    saved = session('reflow-save', book, ['--state-dir', state], first)

    def literal(child, screen, wait):
        wait(lambda t: 'OPENING TEXT' in t and 'keep spaces' in t and reading_mark(t) == (1, 0), 'literal-start')
        lines = screen().splitlines()
        indented = next(line for line in lines if 'keep spaces' in line)
        following = next(line for line in lines if 'NEXT' in line and 'SOURCE' not in line)
        require(indented.index('keep spaces') - following.index('NEXT') == 4, 'Literal indentation changed')
        child.send(b'\x1b[F')
        wait(lambda t: 'LAST TEXT' in t and reading_mark(t) > (1, 0), 'literal-end')
        return reading_mark(screen())
    literal_saved = session('literal-save', book, ['--state-dir', state, '--text-mode', 'literal'], literal)
    require(saved != literal_saved, 'Fixture did not distinguish paragraph policies')

    def restored(child, screen, wait):
        wait(lambda t: 'LAST TEXT' in t and reading_mark(t) == saved, 'reflow-restored')
    session('reflow-restore', book, ['--state-dir', state], restored)

    def legacy(child, screen, wait):
        wait(lambda t: 'Привет, Ёж!' in t and reading_mark(t) == (1, 0), 'legacy-decoded')
    session('cp1251', cp, ['--no-state', '--encoding', 'windows-1251'], legacy)

    def unicode(child, screen, wait):
        wait(lambda t: 'UNICODE Привет' in t and reading_mark(t) == (1, 0), 'utf16-decoded')
    session('utf16be-auto', utf16, ['--no-state'], unicode)
    require(len([p for p in state.rglob('*.xml') if p.name != 'recent.xml']) == 2, 'Text policies did not have separate bookmarks')
    (ev / 'summary.json').write_text(json.dumps({'passed': True, 'checks': checks, 'reflow_saved_row': saved,
        'literal_saved_row': literal_saved, 'physical_pixels_verified': False, 'host_capabilities': synthetic_graphics_profile()}, indent=2) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True, type=Path, help='Built Reader executable; launched only in owned hidden sessions.')
    parser.add_argument('--evidence-dir', required=True, type=Path, help='New private output directory for fixtures/state/VT/JSON; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Windows only: existing ConPTY DLL; default system runtime.')
    args = parser.parse_args()
    try:
        run(args)
    except Exception as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
