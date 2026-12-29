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
import re
import textwrap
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
    dos = ev / 'dos.txt'
    dos.write_bytes('DOS Привет, Ёж!'.encode('cp866'))
    koi8 = ev / 'koi8.txt'
    koi8.write_bytes('KOI Привет, Ёж!'.encode('koi8-r'))
    auto_book = ev / 'auto-cp866.txt'
    auto_prose = ('Утром читатель открыл новую книгу и увидел знакомые строки. '
                  'За окном тихо шумели деревья, а на столе лежали письма и старые карты. '
                  'В каждой главе рассказ продолжался: путешественники спорили о дороге, '
                  'находили ответы и записывали свои наблюдения. Иногда короткое слово '
                  'меняло смысл целого предложения. Хорошая библиотека сохраняет не только '
                  'названия, но и возможность прочитать каждую страницу без странных символов.\n\n')
    auto_book.write_bytes((auto_prose * 3).encode('cp866'))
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
    saved = session('reflow-save', book, ['--state-dir', state, '--text-mode', 'reflow'], first)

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
    session('reflow-restore', book, ['--state-dir', state, '--text-mode', 'reflow'], restored)

    def legacy(child, screen, wait):
        wait(lambda t: 'Привет, Ёж!' in t and reading_mark(t) == (1, 0), 'legacy-decoded')
    session('cp1251', cp, ['--no-state', '--encoding', 'windows-1251'], legacy)

    def detected(child, screen, wait):
        wait(lambda t: 'Утром читатель открыл новую книгу' in t and 'cp866 (detected)' in t and
                       'Text encoding' not in t, 'cp866-auto-detected')
    session('cp866-auto-detected', auto_book, ['--no-state'], detected)

    def unicode(child, screen, wait):
        wait(lambda t: 'UNICODE Привет' in t and reading_mark(t) == (1, 0), 'utf16-decoded')
    session('utf16be-auto', utf16, ['--no-state'], unicode)

    def click(child, screen, caption):
        lines = screen().splitlines()
        row = next(i for i, line in enumerate(lines) if caption in line)
        column = lines[row].index(caption) + len(caption) // 2
        child.send(f'\x1b[<0;{column+1};{row+1}M\x1b[<0;{column+1};{row+1}m'.encode())

    def dos_choice(child, screen, wait):
        wait(lambda t: 'Text encoding' in t and 'CP866 (DOS Cyrillic)' in t, 'encoding-offer')
        child.resize(80, 28)
        wait(lambda t: 'Text encoding' in t and 'CP866 (DOS Cyrillic)' in t, 'encoding-after-resize')
        child.send(b'\x06ignored')
        wait(lambda t: 'Text encoding' in t and 'Find text' not in t, 'modal-input-isolated')
        click(child, screen, 'CP866 (DOS Cyrillic)')
        wait(lambda t: 'DOS Привет, Ёж!' in t and 'Text encoding' not in t, 'dos-selected')
    session('cp866-choice', dos, ['--no-state', '--encoding', 'strict', '--theme', 'dark'], dos_choice)

    def ambiguous_choice(child, screen, wait):
        wait(lambda t: 'Text encoding' in t and 'CP866 (DOS Cyrillic)' in t, 'ambiguous-auto-offer')
        click(child, screen, 'CP866 (DOS Cyrillic)')
        wait(lambda t: 'DOS Привет, Ёж!' in t and 'cp866 (explicit)' in t and 'Text encoding' not in t,
             'ambiguous-manual-decoded')
    session('cp866-ambiguous-choice', dos, ['--no-state'], ambiguous_choice)

    def koi_choice(child, screen, wait):
        wait(lambda t: 'Text encoding' in t and 'KOI8-R (Cyrillic)' in t, 'encoding-offer')
        click(child, screen, 'KOI8-R (Cyrillic)')
        wait(lambda t: 'KOI Привет, Ёж!' in t and 'Text encoding' not in t, 'koi-selected')
    session('koi8-choice', koi8, ['--no-state', '--encoding', 'strict', '--theme', 'light'], koi_choice)

    def cancel_encoding(child, screen, wait):
        wait(lambda t: 'OPENING TEXT' in t, 'old-book')
        child.send(b'\x0f')
        wait(lambda t: '[ Open book ]' in t, 'file-chooser')
        child.send(b'\x01' + str(dos.resolve()).encode('utf-8') + b'\r')
        wait(lambda t: 'Text encoding' in t, 'encoding-offer')
        child.send(b'\x1b')
        wait(lambda t: 'Text encoding' not in t and 'OPENING TEXT' in t, 'cancel-keeps-book')
    session('encoding-cancel', book, ['--no-state', '--encoding', 'strict'], cancel_encoding)

    def manual_same(child, screen, wait):
        wait(lambda t: 'OPENING TEXT' in t, 'manual-start')
        child.send(b'\x1b[F')
        wait(lambda t: 'LAST TEXT' in t, 'manual-end')
        before = reading_mark(screen())
        child.send(b'\x1be')
        wait(lambda t: 'Text encoding' in t and 'Suggested: utf-8' in t, 'manual-choice')
        child.send(b'\t' + b'\x1b[B' * 4 + b'\x1b')
        wait(lambda t: 'Text encoding' not in t and 'LAST TEXT' in t, 'manual-cancel-selection')
        child.send(b'\x1be')
        wait(lambda t: 'Text encoding' in t and 'Suggested: utf-8' in t, 'manual-reopen')
        child.send(b'\r')
        wait(lambda t: 'Text encoding' not in t and 'LAST TEXT' in t and reading_mark(t) == before,
             'same-encoding-keeps-position')
    session('encoding-manual-same', book, ['--no-state'], manual_same)

    def manual_change(child, screen, wait):
        wait(lambda t: 'OPENING TEXT' in t and 'utf-8' in t, 'manual-change-start')
        child.send(b'\x1be')
        wait(lambda t: 'Text encoding' in t and 'Windows-1252 (Western)' in t, 'manual-change-choice')
        click(child, screen, 'Windows-1252 (Western)')
        wait(lambda t: 'OPENING TEXT' in t and 'Text encoding' not in t and 'windows-1252' in t,
             'manual-change-applied')
    session('encoding-manual-change', book, ['--no-state'], manual_change)

    def scroll_choices(child, screen, wait):
        wait(lambda t: 'Text encoding' in t and 'CP866 (DOS Cyrillic)' in t, 'scroll-choice-start')
        lines = screen().splitlines()
        row = next(i for i, line in enumerate(lines) if 'CP866 (DOS Cyrillic)' in line)
        column = lines[row].index('CP866 (DOS Cyrillic)') + 4
        child.send(f'\x1b[<65;{column+1};{row+1}M'.encode() * 6)
        wait(lambda t: 'ISO-8859-2' in t, 'scroll-choice-wheel')
        previous = {int(n) for n in re.findall(r'ISO-8859-(\d+)\b', screen())}
        child.send(b'\x1b[6~')
        wait(lambda t: any(int(n) > max(previous) for n in re.findall(r'ISO-8859-(\d+)\b', t)),
             'scroll-choice-page-down')
        child.send(b'\x1b')
        wait(lambda t: 'Text encoding' not in t, 'scroll-choice-cancel')
    session('encoding-scroll', dos, ['--no-state', '--encoding', 'strict'], scroll_choices)

    def scroll_and_select(child, screen, wait):
        wait(lambda t: 'OPENING TEXT' in t, 'scroll-enter-start')
        child.send(b'\x1be')
        wait(lambda t: 'Text encoding' in t and 'CP866 (DOS Cyrillic)' in t, 'scroll-enter-choice')
        lines = screen().splitlines()
        row = next(i for i, line in enumerate(lines) if 'CP866 (DOS Cyrillic)' in line)
        column = lines[row].index('CP866 (DOS Cyrillic)') + 4
        child.send(f'\x1b[<65;{column+1};{row+1}M'.encode() * 6)
        wait(lambda t: 'ISO-8859-2' in t, 'scroll-enter-wheel')
        previous = {int(n) for n in re.findall(r'ISO-8859-(\d+)\b', screen())}
        child.send(b'\x1b[6~')
        wait(lambda t: any(int(n) > max(previous) for n in re.findall(r'ISO-8859-(\d+)\b', t)),
             'scroll-enter-page-down')
        child.send(b'\x1b[F')
        wait(lambda t: 'ISO-2022-JP (Japanese)' in t, 'scroll-enter-end')
        child.send(b'\r')
        wait(lambda t: 'Text encoding' not in t and 'OPENING TEXT' in t and 'iso-2022-jp' in t,
             'scroll-enter-selected-codec')
    session('encoding-scroll-enter', book, ['--no-state'], scroll_and_select)
    require(len([p for p in state.rglob('*.xml') if p.name != 'recent.xml']) == 2, 'Text policies did not have separate bookmarks')
    verse = ev / 'verse-auto.txt'
    verse.write_text(('AUTO VERSE opening.\n    A shorter echo,\n        The river bends.\n'
                      'Another distant call;\n    Beneath the open sky,\n        A final turn.\n'
                      'The path returns,\n    And rests at home.\n') * 24 + 'AUTO VERSE END.\n', encoding='utf-8')
    prose = ev / 'prose-auto.txt'
    prose.write_text('PROSE OPENING. ' + 'An ordinary paragraph continues in flowing words. ' * 25 + '\n', encoding='utf-8')
    automatic_state = ev / 'automatic-state'

    def automatic_layout(child, screen, wait):
        wait(lambda t: 'AUTO VERSE opening.' in t and 'literal (auto)' in t, 'auto-verse-start')
        lines = screen().splitlines()
        base = next(line for line in lines if 'AUTO VERSE opening.' in line)
        indented = next(line for line in lines if 'A shorter echo,' in line)
        require(indented.index('A shorter echo,') - base.index('AUTO VERSE opening.') == 4,
                'Automatic literal indentation changed')
        child.send(b'\x0f')
        wait(lambda t: '[ Open book ]' in t, 'auto-prose-dialog')
        child.send(b'\x01' + str(prose.resolve()).encode('utf-8') + b'\r')
        wait(lambda t: 'PROSE OPENING.' in t and 'literal (auto)' in t, 'auto-prose-opened')
        child.send(b'\x0f')
        wait(lambda t: '[ Open book ]' in t, 'auto-verse-dialog')
        child.send(b'\x01' + str(verse.resolve()).encode('utf-8') + b'\r')
        wait(lambda t: 'AUTO VERSE opening.' in t and 'literal (auto)' in t, 'auto-verse-reopened')
        child.send(b'\x1b[F')
        wait(lambda t: 'AUTO VERSE END.' in t and reading_mark(t) > (1, 0), 'auto-verse-end')
        return reading_mark(screen())
    automatic_saved = session('automatic-layout-save', verse, ['--state-dir', automatic_state], automatic_layout)

    def same_layout_restored(child, screen, wait):
        wait(lambda t: 'AUTO VERSE END.' in t and reading_mark(t) == automatic_saved and
                       'literal (explicit)' in t, 'automatic-position-shared')
    session('automatic-literal-position', verse,
            ['--state-dir', automatic_state, '--text-mode', 'literal'], same_layout_restored)

    def different_layout(child, screen, wait):
        wait(lambda t: 'AUTO VERSE opening.' in t and reading_mark(t) == (1, 0) and
                       'reflow (explicit)' in t, 'automatic-position-isolated')
    session('automatic-reflow-position', verse,
            ['--state-dir', automatic_state, '--text-mode', 'reflow'], different_layout)
    indented_book = ev / 'indented-prose.txt'
    indented_text = '\n'.join(textwrap.fill(
        ('INDENTED OPENING. ' if i == 0 else f'Paragraph {i}. ') +
        'Source lines are wrapped, but the next first-line indent begins a new paragraph. ' * 3,
        width=76, initial_indent='     ', subsequent_indent='') for i in range(8)) + '\nINDENTED END.\n'
    indented_book.write_text(indented_text, encoding='utf-8')
    indented_state = ev / 'indented-state'

    def old_reflow_save(child, screen, wait):
        wait(lambda t: 'INDENTED OPENING.' in t and 'reflow (explicit)' in t, 'indented-old-open')
        child.send(b'\x1b[F')
        wait(lambda t: 'INDENTED END.' in t and reading_mark(t) > (1, 0), 'indented-old-end')
        return reading_mark(screen())
    old_reflow_mark = session('indented-explicit-old-save', indented_book,
        ['--state-dir', indented_state, '--text-mode', 'reflow'], old_reflow_save)

    def indented_auto_save(child, screen, wait):
        wait(lambda t: 'INDENTED OPENING.' in t and 'literal (auto)' in t and
                       reading_mark(t) == (1, 0), 'indented-new-policy-start')
        child.send(b'\x1b[F')
        wait(lambda t: 'INDENTED END.' in t and reading_mark(t) > (1, 0), 'indented-new-end')
        return reading_mark(screen())
    indented_mark = session('indented-auto-save', indented_book,
        ['--state-dir', indented_state], indented_auto_save)

    def indented_auto_restore(child, screen, wait):
        wait(lambda t: 'INDENTED END.' in t and 'literal (auto)' in t and
                       reading_mark(t) == indented_mark, 'indented-new-restored')
    session('indented-auto-restore', indented_book, ['--state-dir', indented_state], indented_auto_restore)

    def old_reflow_restore(child, screen, wait):
        wait(lambda t: 'INDENTED END.' in t and 'reflow (explicit)' in t and
                       reading_mark(t) == old_reflow_mark, 'indented-old-restored')
    session('indented-explicit-old-restore', indented_book,
        ['--state-dir', indented_state, '--text-mode', 'reflow'], old_reflow_restore)
    faithful = ev / 'source-faithful.txt'
    long_line = 'LONG_START_' + 'x' * 160 + '_LONG_END'
    faithful.write_text('SOURCE TITLE\n     AUTHOR LINE\n\n     SOURCE FIRST  double  spaces\n'
                        'NEXT ORIGINAL LINE\n\tTAB SOURCE\n' + long_line + '\nAFTER LONG LINE\n', encoding='utf-8')

    def faithful_layout(child, screen, wait):
        wait(lambda t: 'AFTER LONG LINE' in t and 'literal (auto)' in t, 'source-layout-visible')
        lines = screen().splitlines()
        title_row = next(i for i, line in enumerate(lines) if 'SOURCE TITLE' in line)
        column = lines[title_row].index('SOURCE TITLE')
        author_row = next(i for i, line in enumerate(lines) if 'AUTHOR LINE' in line)
        first_row = next(i for i, line in enumerate(lines) if 'SOURCE FIRST  double  spaces' in line)
        tab_row = next(i for i, line in enumerate(lines) if 'TAB SOURCE' in line)
        require(author_row == title_row + 1 and first_row == author_row + 2,
                'AUTO lost original line or blank-line boundaries')
        require(lines[author_row].index('AUTHOR LINE') == column + 5 and
                lines[first_row].index('SOURCE FIRST') == column + 5,
                'AUTO lost source first-line indentation')
        require(lines[tab_row].index('TAB SOURCE') == column + 4, 'Source TAB stop changed')
        start = next(i for i, line in enumerate(lines) if 'LONG_START_' in line)
        finish = next(i for i, line in enumerate(lines) if '_LONG_END' in line)
        restored = ''.join(re.findall(r'LONG_START_|x+|_LONG_END', '\n'.join(lines[start:finish+1])))
        require(finish > start, 'Long source line did not wrap to the viewport')
        require(restored == long_line, 'Viewport wrapping lost long source-line characters')
        after = next(i for i, line in enumerate(lines) if 'AFTER LONG LINE' in line)
        require(after == finish + 1, 'Viewport wrap swallowed the authored following line')
    session('source-faithful-layout', faithful, ['--no-state'], faithful_layout)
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
