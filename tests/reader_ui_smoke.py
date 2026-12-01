# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Hidden Reader chrome checks for Windows ConPTY or Linux PTY.
Run: python tests/reader_ui_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Creates original fixtures and VT/text/color/JSON evidence in a new directory;
starts and closes only owned hidden children, without user reading state or GUI.
--scenario selects commands, contents or all (default). --conpty-dll optionally
selects an existing Windows runtime. Python3 and a built Reader are required.
Exit: 0 pass/help, 1 assertion/runtime/I/O failure, 2 invalid arguments.
Color observations reconstruct VT cells; they are not physical terminal screenshots.
"""
from __future__ import annotations
import argparse
import codecs
import itertools
import json
import os
from pathlib import Path
import re
import sys
import time
import unicodedata
sys.dont_write_bytecode = True
from native_smoke import synthetic_graphics_profile


class ColorScreen:
    """Observe SGR alongside the existing bounded terminal text observer."""
    @staticmethod
    def make(columns, rows):
        from native_smoke import Screen

        class Styled(Screen):
            def __init__(self):
                super().__init__(columns, rows)
                self.input_decoder = codecs.getincrementaldecoder('utf-8')('replace')
                self.current = ('#d8dee9', '#2e3440', False)
                self.colors = [[self.current] * columns for _ in range(rows)]

            def resize(self, width, height):
                super().resize(width, height)
                self.colors = [[self.current] * width for _ in range(height)]

            def csi(self, sequence):
                final = sequence[-1]
                body = sequence[:-1].lstrip('?>!')
                values = [int(v or 0) for v in body.split(';') if not v or v.isdigit()]
                value = values[0] if values else 0
                if final == 'm':
                    fg, bg, bold = self.current
                    index = 0
                    while index < len(values):
                        code = values[index]
                        if code == 0:
                            fg, bg, bold = '#d8dee9', '#2e3440', False
                        elif code == 1:
                            bold = True
                        elif code == 22:
                            bold = False
                        elif code in (38, 48) and values[index + 1:index + 2] == [2] and index + 4 < len(values):
                            color = '#' + ''.join(f'{n:02x}' for n in values[index + 2:index + 5])
                            if code == 38:
                                fg = color
                            else:
                                bg = color
                            index += 4
                        index += 1
                    self.current = fg, bg, bold
                elif final == 'J' and value in (2, 3):
                    self.colors = [[self.current] * self.columns for _ in range(self.rows)]
                elif final in ('K', 'X'):
                    start, end = ((0, self.columns) if value == 2 else
                                  (0, self.x + 1) if value == 1 else (self.x, self.columns))
                    if final == 'X':
                        start, end = self.x, min(self.columns, self.x + (value or 1))
                    self.colors[self.y][start:end] = [self.current] * (end - start)
                super().csi(sequence)

            def feed(self, data):
                for char in self.input_decoder.decode(data):
                    if self.state == 'ground' and char >= ' ' and char != '\x7f' and not unicodedata.combining(char):
                        width = 2 if unicodedata.east_asian_width(char) in ('W', 'F') else 1
                        for x in range(self.x, min(self.columns, self.x + width)):
                            self.colors[self.y][x] = self.current
                    super().feed(char.encode('utf-8'))

            def snapshot(self):
                styles = []
                for row in self.colors:
                    runs, start = [], 0
                    for style, cells in itertools.groupby(row):
                        count = len(list(cells))
                        runs.append([start, start + count, *style])
                        start += count
                    styles.append(runs)
                return {'columns': self.columns, 'rows': self.rows,
                        'text': [''.join(row) for row in self.grid], 'styles': styles,
                        'physical_pixels_verified': False, 'host_capabilities': synthetic_graphics_profile()}

        return Styled()


class Session:
    def __init__(self, args, evidence, name, book, columns=144, rows=32):
        from native_smoke import ConPty
        self.folder = evidence / name
        self.folder.mkdir()
        command = [args.exe.resolve(), '--no-state', '--cell-size', '10x20', book]
        if os.name == 'nt':
            self.child = ConPty(command, columns, rows, conpty_dll=args.conpty_dll)
            self.text = self.child.text
        else:
            from posix_smoke import PtyReader
            self.child = PtyReader(command, columns=columns, rows=rows)
            self.text = self.child.screen.text
        self.sizes = [(0, columns, rows)]
        self.checks = []

    def capture(self, label):
        raw = bytes(self.child.raw)
        screen = ColorScreen.make(self.sizes[0][1], self.sizes[0][2])
        position = 0
        for offset, columns, rows in self.sizes[1:]:
            screen.feed(raw[position:offset])
            screen.resize(columns, rows)
            position = offset
        screen.feed(raw[position:])
        (self.folder / (label + '.txt')).write_text(self.text(), encoding='utf-8')
        (self.folder / (label + '.json')).write_text(json.dumps(screen.snapshot(), ensure_ascii=False), encoding='utf-8')
        self.checks.append(label)
        return screen

    def wait(self, predicate, label):
        self.child.wait(predicate, label)
        self.child.settle()
        self.capture(label)
        return self.text()

    def send(self, keys):
        self.child.send(keys)

    def idle(self):
        # Allow no-op key processing even when it produces no output to await.
        time.sleep(0.3)
        self.child.settle()

    def resize(self, columns, rows):
        self.sizes.append((len(self.child.raw), columns, rows))
        self.child.resize(columns, rows)

    def __enter__(self):
        return self

    def __exit__(self, error_type, error, traceback):
        from native_smoke import require
        try:
            self.send(b'\x1b[21~')
            code = self.child.exit()
            require(code in (0, None), 'Reader did not exit normally')
        finally:
            try:
                (self.folder / 'session.vt').write_bytes(self.child.raw)
            finally:
                self.child.close()
            require(not self.child.forced, 'Owned Reader required forced teardown')


def fixtures(evidence):
    plain = evidence / 'plain.txt'
    plain.write_text('TEXT START\n\n' + ''.join(f'BODY LINE {i:03d} Original reading content.\n\n' for i in range(120)), encoding='utf-8')
    toc = evidence / 'chapters.fb2'
    chapters = ''.join(f'<section id="chapter{i}"><title><p>CHAPTER {i:02d}</p></title>' +
                       ''.join(f'<p>READING CHAPTER {i:02d} paragraph {j:02d} Original chapter body.</p>' for j in range(15)) +
                       '</section>' for i in range(35))
    toc.write_text('<?xml version="1.0" encoding="UTF-8"?><FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">' +
                   '<description><title-info><book-title>Original UI fixture</book-title></title-info></description>' +
                   '<body>' + chapters + '</body></FictionBook>', encoding='utf-8')
    return plain, toc


def commands(args, evidence, plain, toc):
    from native_smoke import require, reading_mark, contents_visible
    checks = []
    with Session(args, evidence, 'plain-wide', plain) as s:
        s.wait(lambda t: 'TEXT START' in t and reading_mark(t) == (1, 0), 'initial')
        screen = s.capture('status-band')
        text = s.text()
        for caption in ['Fit page/width', 'Zoom in', 'Zoom out', 'Next link', 'Previous link', 'Images on/off', 'Contents']:
            require(caption not in text, 'Inapplicable plain-text command remains: ' + caption)
        footer_y = next(i for i, row in enumerate(screen.grid) if re.search(r'block\s+1/\d+', ''.join(row)))
        body_y = next(i for i, row in enumerate(screen.grid) if 'TEXT START' in ''.join(row))
        footer_x = ''.join(screen.grid[footer_y]).index('block ')
        body_x = ''.join(screen.grid[body_y]).index('TEXT START')
        require(screen.colors[footer_y][footer_x][1] != screen.colors[body_y][body_x][1], 'Status background merges into reading text')
        require(sum(c in '─━═-' for c in screen.grid[footer_y - 1]) >= 20, 'Status lacks a visible reading separator')
        columns = []
        for caption, key in [('Open book', 'Ctrl+O'), ('Find text', 'Ctrl+F'), ('Alignment', 'F5')]:
            row = next(line for line in text.splitlines() if caption in line)
            columns.append(row.index(key))
        require(len(set(columns)) == 1, 'Command shortcuts do not form one aligned column')
        s.send(b'\x1b[19~\x1b[1;5A\x1b[1;5B\x1b[17~\x1b[17;2~\x1b[18~')
        s.idle()
        require(reading_mark(s.text()) == (1, 0) and 'No internal links' not in s.text() and 'available for' not in s.text(),
                'Inapplicable shortcuts changed reading or left a warning')
        s.capture('irrelevant-shortcuts')
        missing = evidence / 'missing.fb2'
        s.send(b'\x0f\x01' + str(missing).encode('utf-8') + b'\r')
        s.wait(lambda t: reading_mark(t) is None and 'TEXT START' in t, 'open-error')
        s.send(b'\x0f\x01EDITED PATH')
        s.wait(lambda t: 'EDITED PATH' in t, 'edit-during-notice')
        s.send(b'\x01\x1b')
        s.wait(lambda t: reading_mark(t) == (1, 0) and 'TEXT START' in t, 'dismiss-error')
        # Reader uses IMMEDIATE editing: Escape adopts the latest value and
        # collapses selection. The next character must append, not replace it.
        s.send(b'x')
        s.wait(lambda t: 'EDITED PATHx' in t, 'editor-cancel-passthrough')
        s.send(b'\x0f\x01' + str(missing).encode('utf-8') + b'\r')
        s.wait(lambda t: reading_mark(t) is None, 'second-open-error')
        s.send(b'\x1bOQ\x1b[B')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0), 'navigation-clears-notice')
        s.send(b'\x0f\x01' + str(plain).encode('utf-8') + b'\r')
        s.wait(lambda t: reading_mark(t) == (1, 0) and 'TEXT START' in t, 'reopen')
        s.send(b'\x1b[6~')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0), 'page-down')
        checks += s.checks
    with Session(args, evidence, 'compact-commands', plain, 48, 14) as s:
        s.wait(lambda t: 'TEXT START' in t, 'compact-reading')
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Open book' in t, 'compact-menu')
        s.send(b'\x1b[F')
        s.wait(lambda t: 'Quit' in t and 'F10' in t, 'last-visible-command')
        require('Fit page/width' not in s.text(), 'Hidden command leaked during menu scrolling')
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'TEXT START' in t and 'block ' in t, 'compact-back')
        checks += s.checks
    comic = Path(__file__).resolve().parents[1] / 'samples/comic-demo.cbz'
    with Session(args, evidence, 'comic-commands', comic) as s:
        s.wait(lambda t: 'page 1/3' in t, 'comic-initial')
        for caption in ['Find text', 'Next match', 'Previous match', 'Alignment', 'Next link', 'Previous link']:
            require(caption not in s.text(), 'Text-only command remains for comics: ' + caption)
        require('Fit page/width' in s.text() and 'Zoom in' in s.text(), 'Comic image commands are unavailable')
        s.send(b'\x1b[17~\x1b[17;2~\x1b[15~')
        s.idle()
        require('page 1/3' in s.text() and 'No internal links' not in s.text(), 'Comic text shortcuts left a warning')
        s.send(b'\x1b[18~')
        s.wait(lambda t: 'hidden' in t.lower() or 'disabled' in t.lower(), 'comic-hide')
        s.send(b'\x1b[18~')
        s.wait(lambda t: 'page 1/3' in t and 'Comic images are hidden' not in t and 'Comic images are disabled' not in t,
               'comic-show')
        s.send(b'\x0f\x01' + str(plain).encode('utf-8') + b'\r')
        s.wait(lambda t: 'TEXT START' in t and 'Find text' in t and 'Zoom in' not in t, 'comic-to-text-capabilities')
        s.resize(100, 32)
        s.wait(lambda t: 'TEXT START' in t, 'intermediate-width')
        s.send(b'\x0f\x01' + str(toc).encode('utf-8') + b'\r')
        s.wait(lambda t: 'READING CHAPTER 00' in t, 'open-contents-book')
        s.send(b'\x1bOS')
        s.wait(lambda t: contents_visible(t), 'contents-without-inline-links')
        if 'Commands / Tab focus' in s.text():
            require('Follow link' in s.text(), 'Visible commands omit applicable contents activation')
        s.send(b'\x1b[B\r')
        s.wait(lambda t: 'READING CHAPTER 01' in t and (reading_mark(t) or (0, 0)) > (1, 0), 'contents-activate-without-inline-links')
        checks += s.checks
    return checks


def contents(args, evidence, toc, plain):
    from native_smoke import require, reading_mark, contents_visible
    checks = []
    def selected(text, count=35):
        matches = [re.search(r'(\d+)/' + str(count) + r' \| Enter read', line[:35]) for line in text.splitlines()]
        return next((int(match[1]) for match in matches if match), None)

    with Session(args, evidence, 'contents-responsive', toc, 160, 36) as s:
        s.wait(lambda t: 'READING CHAPTER 00' in t, 'wide-initial')
        s.send(b'\x1bOS')
        s.wait(lambda t: any('CHAPTER 01' in row[:35] for row in t.splitlines()) and 'READING CHAPTER 00' in t, 'wide-contents')
        text = s.text()
        entry = next(line for line in text.splitlines() if 'CHAPTER 01' in line)
        body = next(line for line in text.splitlines() if 'READING CHAPTER 00' in line)
        require(entry.index('CHAPTER 01') < body.index('READING CHAPTER 00'), 'Contents did not appear to the left of reading')
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Open book' in t and 'READING CHAPTER 00' in t, 'contents-to-commands')
        s.send(b'\x1bOS')
        s.wait(lambda t: selected(t) == 1 and 'READING CHAPTER 00' in t, 'commands-to-contents')
        s.send(b'\x1b')
        s.idle()
        s.send(b'\x1b[B')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0) and selected(t) == 1, 'escape-returns-book-focus')
        s.send(b'\x1b[H')
        s.wait(lambda t: reading_mark(t) == (1, 0), 'book-home-with-sidebar')
        s.send(b'\x1bOS\x1b[6~')
        s.wait(lambda t: (selected(t) or 0) > 1 and reading_mark(t) == (1, 0), 'contents-page-down')
        s.send(b'\x1b[5~')
        s.wait(lambda t: selected(t) == 1 and reading_mark(t) == (1, 0), 'contents-page-up')
        s.send(b'\x1b[<65;5;5M')
        s.wait(lambda t: selected(t) == 4 and reading_mark(t) == (1, 0), 'contents-wheel-down')
        s.send(b'\x1b[<64;5;5M')
        s.wait(lambda t: selected(t) == 1 and reading_mark(t) == (1, 0), 'contents-wheel-up')
        s.send(b'\x1b[B\r')
        s.wait(lambda t: 'READING CHAPTER 01' in t and (reading_mark(t) or (0, 0)) > (1, 0), 'contents-jump')
        s.send(b'\x1b[1;3D')
        s.wait(lambda t: 'READING CHAPTER 00' in t, 'contents-back')
        s.send(b'\x1bOS')
        s.resize(48, 20)
        s.wait(lambda t: 'CHAPTER 01' in t and 'READING CHAPTER' not in t, 'narrow-contents')
        s.resize(160, 36)
        s.wait(lambda t: any('CHAPTER 01' in row[:35] for row in t.splitlines()) and 'READING CHAPTER 00' in t, 'wide-restored')
        s.send(b'\x1b[H')
        s.wait(lambda t: any('CHAPTER 02' in row[:35] for row in t.splitlines()), 'contents-home')
        lines = s.text().splitlines()
        mouse_row = next(index for index, row in enumerate(lines) if 'CHAPTER 02' in row[:35])
        mouse_column = lines[mouse_row].index('CHAPTER 02') + 2
        s.send(f'\x1b[<0;{mouse_column + 1};{mouse_row + 1}M\x1b[<0;{mouse_column + 1};{mouse_row + 1}m'.encode())
        s.wait(lambda t: 'READING CHAPTER 02' in t and (reading_mark(t) or (0, 0)) > (1, 0), 'contents-mouse-jump')
        s.send(b'\x1b[1;3D')
        s.wait(lambda t: 'READING CHAPTER 00' in t, 'mouse-jump-back')
        s.send(b'\x1bOS\x1b[F')
        s.wait(lambda t: any('CHAPTER 34' in row[:35] for row in t.splitlines()), 'contents-end-selected')
        s.send(b'\r')
        s.wait(lambda t: 'READING CHAPTER 34' in t, 'contents-end-jump')
        s.send(b'\x0f\x01' + str(plain).encode('utf-8') + b'\r')
        s.wait(lambda t: 'TEXT START' in t and 'CHAPTER 01' not in t and 'READING CHAPTER' not in t, 'replace-book')
        checks += s.checks
    comic = Path(__file__).resolve().parents[1] / 'samples/comic-demo.cbz'
    with Session(args, evidence, 'contents-comic', comic, 160, 36) as s:
        s.wait(lambda t: 'page 1/3' in t, 'comic-contents-initial')
        s.send(b'\x1bOS')
        s.wait(lambda t: selected(t, 3) == 1 and 'page 1/3' in t, 'comic-wide-contents')
        s.send(b'\x1b[B\r')
        s.wait(lambda t: 'page 2/3' in t and selected(t, 3) == 2, 'comic-contents-jump')
        s.send(b'\x1b[1;3D')
        s.wait(lambda t: 'page 1/3' in t and selected(t, 3) == 2, 'comic-contents-back')
        s.send(b'\x1bOS')
        s.resize(48, 20)
        s.wait(lambda t: contents_visible(t), 'comic-narrow-contents')
        s.send(b'\x1b')
        s.wait(lambda t: not contents_visible(t) and 'page 1/3' in t, 'comic-narrow-escape')
        checks += s.checks
    return checks


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built native Reader executable.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New directory for fixtures and VT/text/color/JSON results; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Windows only: existing ConPTY runtime; omitted uses system runtime.')
    parser.add_argument('--scenario', choices=['commands', 'contents', 'all'], default='all', help='Interaction group to check; default all.')
    args = parser.parse_args()
    try:
        evidence = args.evidence_dir.resolve()
        evidence.mkdir(parents=True, exist_ok=False)
        plain, toc = fixtures(evidence)
        checks = []
        if args.scenario in ('commands', 'all'):
            checks += commands(args, evidence, plain, toc)
        if args.scenario in ('contents', 'all'):
            checks += contents(args, evidence, toc, plain)
        (evidence / 'summary.json').write_text(json.dumps({'passed': True, 'checks': checks, 'physical_pixels_verified': False, 'host_capabilities': synthetic_graphics_profile()}, indent=2) + '\n')
        print(f'Passed {len(checks)} Reader UI observations.')
    except Exception as error:
        print(f'{type(error).__name__}: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
