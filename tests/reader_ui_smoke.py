# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Hidden Reader chrome checks for Windows ConPTY or Linux PTY.
Run: python tests/reader_ui_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Creates original fixtures and VT/text/color/JSON/input-trace evidence in a new directory;
starts and closes only owned hidden children, without user reading state or GUI.
--scenario selects commands, contents, themes, keymaps, library, opds, details, ux, settings, chooser, source or all (default). --conpty-dll optionally
selects an existing Windows runtime. Python3 and a built Reader are required.
Exit: 0 pass/help, 1 assertion/runtime/I/O failure, 2 invalid arguments.
Color observations reconstruct VT cells; they are not physical terminal screenshots.
"""
from __future__ import annotations
import argparse
import base64
import codecs
import itertools
import hashlib
import http.server
import threading
import urllib.parse
import json
import os
from pathlib import Path
import re
import sqlite3
import sys
import time
import unicodedata
import zlib
import struct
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
    def __init__(self, args, evidence, name, book, columns=144, rows=32, *, theme=None, state=None, default_colors=None, extra_args=()):
        from native_smoke import ConPty
        self.folder = evidence / name
        self.folder.mkdir()
        (self.folder / 'host.json').write_text(json.dumps({
            'default_color_replies_hex': {str(key): value.hex() for key, value in (default_colors or {}).items()},
            'theme_override': theme, 'state_enabled': state is not None, 'physical_pixels_verified': False,
        }, indent=2) + '\n')
        command = [args.exe.resolve(), '--cell-size', '10x20']
        command += ['--no-state'] if state is None else ['--state-dir', state]
        if theme is not None:
            command += ['--theme', theme]
        command += list(extra_args)
        if book is not None:
            command += [book]
        if os.name == 'nt':
            self.child = ConPty(command, columns, rows, conpty_dll=args.conpty_dll, default_colors=default_colors)
            self.text = self.child.text
        else:
            from posix_smoke import PtyReader
            self.child = PtyReader(command, columns=columns, rows=rows, default_colors=default_colors)
            self.text = self.child.screen.text
        self.sizes = [(0, columns, rows)]
        self.checks = []
        self.quit_keys = b'\x1b[21~'

    def alive(self):
        """Inspect the owned child through the host-specific process API, without I/O."""
        return self.child.alive() if os.name == 'nt' else self.child.process.poll() is None

    def observe(self):
        """Reconstruct one immutable output snapshot with its complete resize history."""
        raw = bytes(self.child.raw)
        sizes = tuple(self.sizes)
        # A terminal displays synchronized output only after its closing marker.
        # Never derive click coordinates or accept palette colors from a torn frame.
        begin = raw.rfind(b'\x1b[?2026h')
        end = raw.rfind(b'\x1b[?2026l')
        if begin > end:
            raw = raw[:begin]
        screen = ColorScreen.make(sizes[0][1], sizes[0][2])
        position = 0
        for offset, columns, rows in sizes[1:]:
            screen.feed(raw[position:offset])
            screen.resize(columns, rows)
            position = offset
        screen.feed(raw[position:])
        return screen

    def capture(self, label, *, screen=None):
        screen = self.observe() if screen is None else screen
        text = '\n'.join(''.join(row).rstrip() for row in screen.grid)
        (self.folder / (label + '.txt')).write_text(text, encoding='utf-8')
        (self.folder / (label + '.json')).write_text(json.dumps(screen.snapshot(), ensure_ascii=False), encoding='utf-8')
        self.checks.append(label)
        return screen

    def record_input(self, kind, **details):
        """Record attempted fixture input, geometry and pre-send output offsets."""
        row = {'time': time.monotonic(), 'kind': kind, 'raw_offset': len(self.child.raw),
               'columns': self.sizes[-1][1], 'rows': self.sizes[-1][2], **details}
        with (self.folder / 'input-trace.jsonl').open('a', encoding='utf-8') as stream:
            stream.write(json.dumps(row) + '\n')

    def wait(self, predicate, label):
        self.child.wait(predicate, label)
        self.child.settle()
        self.capture(label)
        return self.text()

    def send(self, keys):
        self.record_input('send', hex=keys.hex())
        self.child.send(keys)

    def idle(self):
        # Allow no-op key processing even when it produces no output to await.
        time.sleep(0.3)
        self.child.settle()

    def resize(self, columns, rows):
        self.record_input('resize', next_columns=columns, next_rows=rows)
        self.sizes.append((len(self.child.raw), columns, rows))
        self.child.resize(columns, rows)

    def __enter__(self):
        return self

    def __exit__(self, error_type, error, traceback):
        from native_smoke import require
        try:
            self.send(self.quit_keys)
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


def menuAction(session, caption, label):
    """Reach an existing action through the always-visible quiet-reading menu."""
    if 'Menu / Tab focus' not in session.text():
        clickCaption(session, '[ Menu')
    session.wait(lambda t: 'Menu / Tab focus' in t and caption in t, label)
    clickCaption(session, caption)


def openFileDialog(session, label):
    session.send(b'\x0f')
    session.wait(lambda t: '[ Open book ]' in t and 'Up' in t, label)


def replaceDialogPath(session, path):
    session.send(b'\x0c\x01' + b'\x1b[3~' * 512 + str(path).encode('utf-8'))


def openBook(session, path, label):
    openFileDialog(session, label + '-dialog')
    replaceDialogPath(session, path)
    session.send(b'\r')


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
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Menu / Tab focus' in t and 'Open book' in t, 'explicit-wide-commands')
        text = s.text()
        columns = []
        for caption, key in [('Open book', 'Ctrl+O'), ('Find text', 'Ctrl+F'), ('Alignment', 'F5')]:
            row = next(line for line in text.splitlines() if caption in line)
            columns.append(row.index(key))
        require(len(set(columns)) == 1, 'Command shortcuts do not form one aligned column')
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Menu / Tab focus' not in t and reading_mark(t) == (1, 0), 'explicit-wide-reading')
        s.send(b'\x1b[19~\x1b[1;5A\x1b[1;5B\x1b[17~\x1b[17;2~\x1b[18~')
        s.idle()
        require(reading_mark(s.text()) == (1, 0) and 'No internal links' not in s.text() and 'available for' not in s.text(),
                'Inapplicable shortcuts changed reading or left a warning')
        s.capture('irrelevant-shortcuts')
        missing = evidence / 'missing.fb2'
        openBook(s, missing, 'missing-open')
        s.wait(lambda t: '[ Open book ]' in t and 'Path unavailable' in t, 'open-error')
        replaceDialogPath(s, 'EDITED PATH')
        s.wait(lambda t: 'EDITED PATH' in t, 'edit-during-notice')
        s.send(b'\x1b')
        s.wait(lambda t: '[ Open book ]' not in t and reading_mark(t) == (1, 0) and 'TEXT START' in t,
               'dismiss-error')
        require('EDITED PATH' not in s.text(), 'Escape left the dialog visible')
        s.send(b'\x1b[B')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0), 'editor-cancel-returns-reading-focus')
        before_error = reading_mark(s.text())
        openBook(s, missing, 'second-missing-open')
        s.wait(lambda t: '[ Open book ]' in t and 'Path unavailable' in t, 'second-open-error')
        s.send(b'\x1b')
        s.wait(lambda t: '[ Open book ]' not in t and reading_mark(t) == before_error,
               'second-error-cancel-restores-reading')
        s.send(b'\x1b[B')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > before_error, 'navigation-after-cancel')
        openBook(s, plain, 'reopen')
        s.wait(lambda t: '[ Open book ]' not in t and reading_mark(t) == (1, 0) and 'TEXT START' in t, 'reopen')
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
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Fit page/width' in t, 'comic-explicit-commands')
        for caption in ['Find text', 'Next match', 'Previous match', 'Alignment', 'Next link', 'Previous link']:
            require(caption not in s.text(), 'Text-only command remains for comics: ' + caption)
        require('Fit page/width' in s.text() and 'Zoom in' in s.text(), 'Comic image commands are unavailable')
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Menu / Tab focus' not in t, 'comic-return-reading')
        s.send(b'\x1b[17~\x1b[17;2~\x1b[15~')
        s.idle()
        require('page 1/3' in s.text() and 'No internal links' not in s.text(), 'Comic text shortcuts left a warning')
        s.send(b'\x1b[18~')
        s.wait(lambda t: 'hidden' in t.lower() or 'disabled' in t.lower(), 'comic-hide')
        s.send(b'\x1b[18~')
        s.wait(lambda t: 'page 1/3' in t and 'Comic images are hidden' not in t and 'Comic images are disabled' not in t,
               'comic-show')
        openBook(s, plain, 'open-plain')
        s.wait(lambda t: 'TEXT START' in t, 'comic-to-text-open')
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Find text' in t and 'Zoom in' not in t, 'comic-to-text-capabilities')
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Menu / Tab focus' not in t, 'text-return-reading')
        s.resize(100, 32)
        s.wait(lambda t: 'TEXT START' in t, 'intermediate-width')
        openBook(s, toc, 'open-toc')
        s.wait(lambda t: 'READING CHAPTER 00' in t, 'open-contents-book')
        s.send(b'\x1bOS')
        s.wait(lambda t: contents_visible(t), 'contents-without-inline-links')
        if 'Menu / Tab focus' in s.text():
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
        openBook(s, plain, 'open-plain')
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


def themes(args, evidence, plain):
    from native_smoke import require

    light = {10: b'\x1b]10;rgb:20/20/20\x07', 11: b'\x1b]11;rgb:f4f4/f4f4/f4f4\x1b\\'}
    dark = ('#d8dee9', '#2e3440')
    checks = []

    def body_colors(screen):
        for y, row in enumerate(screen.grid):
            text = ''.join(row)
            if 'TEXT START' in text:
                return screen.colors[y][text.index('TEXT START')][:2]
        raise AssertionError('The theme switch lost the reading anchor')

    # Keep palette assertions independent of TXT auto-detection choosing literal code surfaces.
    cases = [('auto-light', 'auto', light, ('#202020', '#f4f4f4')),
             ('manual-dark', 'dark', light, dark),
             ('manual-light', 'light', {}, ('#4c4f69', '#eff1f5')),
             ('auto-no-reply', 'auto', {}, dark),
             ('auto-partial', 'auto', {10: light[10]}, dark),
             ('auto-malformed', 'auto', {10: b'\x1b]10;rgb:zz/00/00\x07', 11: light[11]}, dark),
             ('auto-low-contrast', 'auto', {10: b'\x1b]10;rgb:eee/eee/eee\x07',
                                            11: b'\x1b]11;rgb:eee/eee/eee\x07'}, ('#000000', '#eeeeee'))]
    for name, mode, replies, expected in cases:
        with Session(args, evidence, name, plain, theme=mode, default_colors=replies,
                     extra_args=['--text-mode', 'reflow']) as s:
            s.wait(lambda t: 'TEXT START' in t, name + '-ready')
            require(body_colors(s.capture(name + '-colors')) == expected, 'Unexpected body colors in ' + name)
            require(s.child.color_queries == {10: 1, 11: 1}, 'Startup must observe each default color once')
            if name == 'auto-light':
                for next_mode, next_colors in [('light', ('#4c4f69', '#eff1f5')),
                                               ('paper', ('#48392d', '#faf4e3')), ('dark', dark),
                                               ('midnight', ('#dde2e5', '#101319')),
                                               ('auto', ('#202020', '#f4f4f4'))]:
                    s.send(b'\x1b[24~')
                    s.wait(lambda t, m=next_mode: 'Theme: ' + m in t, 'cycle-' + next_mode)
                    require(body_colors(s.capture('cycle-' + next_mode + '-colors')) == next_colors,
                            'Theme cycle did not update chrome and document together')
                openFileDialog(s, 'theme-open-dialog')
                replaceDialogPath(s, 'UNSAVED PATH')
                s.send(b'\x1b[24~x')
                s.wait(lambda t: 'UNSAVED PATHx' in t and '[ Open book ]' in t, 'theme-preserves-editor-focus')
                s.send(b'\x1b')
                s.wait(lambda t: '[ Open book ]' not in t, 'theme-cancel-dialog')
                s.send(b'\x06\x01UNIQUE-THEME-QUERY')
                s.wait(lambda t: 'UNIQUE-THEME-QUERY' in t, 'theme-search-open')
                s.send(b'\x1b[24~x')
                s.wait(lambda t: 'UNIQUE-THEME-QUERYx' in t, 'theme-preserves-search-query-and-focus')
                require(body_colors(s.capture('theme-with-active-search')) == ('#4c4f69', '#eff1f5'),
                        'Active search swallowed the theme command')
                require(s.child.color_queries == {10: 1, 11: 1}, 'Theme cycle repeated the terminal query')
            if name == 'auto-no-reply':
                s.send(light[10] + light[11])
                s.idle()
                require(body_colors(s.capture('late-reports-ignored')) == dark, 'Late reports changed the frozen theme')
            checks += s.checks
        raw = bytes(s.child.raw)
        reports = re.findall(rb'\x1b\](?:10|11);([^\x07\x1b]*)(?:\x07|\x1b\\)', raw)
        require(reports == [b'?', b'?'], 'Reader wrote default colors instead of only querying them')
        require(not re.search(rb'\x1b\](?:4|104|110|111);', raw), 'Reader mutated the terminal palette')

    state = evidence / 'theme-state'
    with Session(args, evidence, 'theme-fast-quit', plain, theme='auto', state=state) as s:
        s.wait(lambda t: 'TEXT START' in t, 'fast-quit-ready')
        s.quit_keys = b'\x1b[24~\x1b[21~'
        checks += s.checks
    import xml.etree.ElementTree as ET
    require(ET.parse(state / 'preferences.xml').getroot().get('theme') == 'light',
            'F12 followed by quit in one input batch lost the selected theme')
    with Session(args, evidence, 'theme-restored', plain, state=state, default_colors=light,
                 extra_args=['--text-mode', 'reflow']) as s:
        s.wait(lambda t: 'TEXT START' in t, 'saved-theme-restored')
        require(body_colors(s.capture('restored-colors')) == ('#4c4f69', '#eff1f5'), 'Saved manual mode lost precedence')
        checks += s.checks
    return checks



def keymaps(args, evidence, plain, toc):
    from native_smoke import require, reading_mark
    checks = []
    with Session(args, evidence, 'keymap-vim', toc, extra_args=['--keymap', 'vim']) as s:
        s.wait(lambda t: 'READING CHAPTER 00' in t, 'vim-ready')
        s.send(b'j')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0), 'vim-down')
        s.send(b'k')
        s.wait(lambda t: reading_mark(t) == (1, 0), 'vim-up')
        s.send(b'G')
        s.wait(lambda t: 'READING CHAPTER 34' in t, 'vim-end')
        s.send(b'gg')
        s.wait(lambda t: reading_mark(t) == (1, 0), 'vim-start')
        s.send(b'G')
        s.wait(lambda t: 'READING CHAPTER 34' in t, 'vim-end-again')
        s.send(b'gx')
        s.idle()
        require('READING CHAPTER 34' in s.text(), 'Mismatched prefix performed an action')
        s.send(b'g\x1bg')
        s.idle()
        require('READING CHAPTER 34' in s.text(), 'Escape did not cancel prefix')
        s.send(b'\x1b')
        s.idle()
        s.send(b'g')
        s.idle()
        s.send(b'\x1b')
        s.idle()
        s.send(b'g\x1b[<0;80;10M\x1b[<0;80;10mg')
        s.idle()
        require('READING CHAPTER 34' in s.text(), 'Mouse did not reset prefix')
        s.send(b'\x1b')
        s.idle()
        s.send(b'g\t')
        s.idle()
        s.send(b'g')
        s.idle()
        require('READING CHAPTER 34' in s.text(), 'Tab did not reset prefix')
        s.send(b'\x1b')
        s.idle()
        s.send(b'\x1bOS')
        s.wait(lambda t: 'Enter read' in t, 'vim-contents')
        s.send(b'gg')
        s.wait(lambda t: '1/35 | Enter read' in t, 'vim-list-start')
        s.send(b'jkj\r')
        s.wait(lambda t: 'READING CHAPTER 01' in t, 'vim-list-select')
        s.send(b'/\x01nNgG')
        s.wait(lambda t: 'nNgG' in t, 'vim-search-literal')
        checks += s.checks
    with Session(args, evidence, 'keymap-emacs', plain, extra_args=['--keymap', 'emacs']) as s:
        s.wait(lambda t: 'TEXT START' in t, 'emacs-ready')
        s.send(b'\x0e')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0), 'emacs-down')
        s.send(b'\x10')
        s.wait(lambda t: reading_mark(t) == (1, 0), 'emacs-up')
        s.send(b'\x18\x06')
        s.wait(lambda t: '[ Open book ]' in t and 'Up' in t, 'emacs-open-dialog')
        replaceDialogPath(s, 'jkgG')
        s.wait(lambda t: 'jkgG' in t, 'emacs-path-literal')
        s.send(b'\x1b[DZ')
        s.wait(lambda t: 'jkgZG' in t, 'emacs-path-navigation')
        checks += s.checks
    state = evidence / 'keymap-state'
    state.mkdir()
    config = state / 'keymap.xml'
    config.write_text('<keymap version="1" profile="vim"/>', encoding='utf-8')
    with Session(args, evidence, 'keymap-reload', plain, state=state) as s:
        s.wait(lambda t: 'TEXT START' in t, 'reload-ready')
        s.send(b'j')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0), 'implicit-vim')
        config.write_text('<keymap version="1" profile="standard"><bind command="down" context="reading" keys="x"/><bind command="theme" context="global" keys="Alt+Z"/></keymap>', encoding='utf-8')
        s.send(b'\x1b[23~')
        s.idle()
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Menu / Tab focus' in t and 'Theme' in t, 'reload-explicit-commands')
        require(any('Alt+Z' in row for row in s.text().splitlines() if 'Theme' in row),
                'Reloaded shortcut missing from command catalog')
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Menu / Tab focus' not in t, 'reload-return-reading')
        s.send(b'\x1b')
        s.idle()
        before = reading_mark(s.text())
        s.send(b'x')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > before, 'reload-remap')
        config.write_text('<keymap version="1"><unknown/></keymap>', encoding='utf-8')
        s.send(b'\x1b[23~')
        s.idle()
        require('Standard fallback:' in s.text(), 'Invalid reload did not show a recoverable fallback notice')
        s.send(b'\x1b')
        s.idle()
        before = reading_mark(s.text())
        s.send(b'x')
        s.idle()
        require(reading_mark(s.text()) == before, 'Invalid reload retained a custom binding')
        s.send(b'\x1b[B')
        s.wait(lambda t: (reading_mark(t) or (0, 0)) > before, 'invalid-falls-back-standard')
        checks += s.checks
    with Session(args, evidence, 'keymap-no-state', plain,
                 extra_args=['--state-dir', state]) as s:
        s.wait(lambda t: 'TEXT START' in t, 'no-state-ready')
        s.send(b'j')
        s.idle()
        require(reading_mark(s.text()) == (1, 0), 'No-state loaded implicit keymap')
        checks += s.checks
    with Session(args, evidence, 'keymap-explicit-standard', plain, state=state,
                 extra_args=['--keymap', 'standard']) as s:
        s.wait(lambda t: 'BODY LINE' in t and reading_mark(t) is not None, 'standard-bypasses-invalid')
        before = reading_mark(s.text())
        s.send(b'j')
        s.idle()
        require(reading_mark(s.text()) == before, 'Explicit standard loaded implicit file')
        checks += s.checks
    return checks

def library(args, evidence, plain):
    from native_smoke import require
    folder = evidence / 'catalogue-fixtures'
    folder.mkdir()
    books = []
    for i in range(20):
        path = folder / f'opaque-{i:02d}.fb2'
        author = 'Иванов' if i == 7 else 'Смирнов'
        body = (f'<?xml version="1.0" encoding="UTF-8"?>'
                f'<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">'
                f'<description><title-info><author><last-name>{author}</last-name></author>'
                f'<book-title>Catalogue Title {i:02d}</book-title></title-info>'
                f'<document-info><id>opaque-id-{i:02d}</id></document-info></description>'
                f'<body><section><p>CATALOGUE BODY {i:02d}</p></section></body></FictionBook>')
        path.write_text(body, encoding='utf-8')
        books.append(path)
    original = {p.name: p.read_bytes() for p in books}
    before = {name: hashlib.sha256(data).hexdigest() for name, data in original.items()}
    second_folder = evidence / 'catalogue-second-folder'
    second_folder.mkdir()
    second_book = second_folder / 'opaque-second.fb2'
    second_bytes = (original[books[7].name]
                    .replace(b'Catalogue Title 07', b'Second Folder Title')
                    .replace(b'CATALOGUE BODY 07', b'SECOND FOLDER BODY')
                    .replace(b'opaque-id-07', b'opaque-id-second'))
    second_book.write_bytes(second_bytes)
    for index in range(100):
        (second_folder / f'page-{index:03d}.fb2').write_bytes(second_bytes.replace(b'Second Folder Title', f'ZZZ Page {index:03d}'.encode()))

    checks = []
    with Session(args, evidence, 'library-memory', None,
                 extra_args=['--library-root', folder]) as s:
        s.wait(lambda t: '20 books | 1 folders | Ready' in t and 'Catalogue Title 07' in t,
               'library-scan')
        s.send(b'\x1b[B')
        s.wait(lambda t: 'Library 2/20 | Enter open' in t, 'library-selection-down')
        s.send(b'\x1b[A')
        s.wait(lambda t: 'Library 1/20 | Enter open' in t, 'library-selection-up')
        s.send(b'\x1bOQ')
        s.wait(lambda t: 'Menu / Tab focus' in t and 'Library 1/20' not in t, 'library-f2-commands')
        s.send(b'\x1bOP')
        s.wait(lambda t: 'Library 1/20 | Enter open' in t, 'library-f1-return')
        s.send(b'\x1bf')
        s.send('иванов'.encode('utf-8'))
        s.wait(lambda t: 'Library 1/1 | Enter open' in t and 'Catalogue Title 07' in t,
               'library-cyrillic-filter')
        s.send(b'\x1bOP')
        s.wait(lambda t: 'F1 Library: add a folder' in t and 'CATALOGUE BODY 07' not in t, 'library-welcome')
        s.send(b'\x1bOP')
        s.wait(lambda t: 'Library 1/1 | Enter open' in t and 'Catalogue Title 07' in t,
               'library-query-retained')
        s.send(b'\r')
        s.wait(lambda t: 'CATALOGUE BODY 07' in t, 'library-open')
        s.send(b'\x1bOP')
        s.wait(lambda t: 'Library 1/1 | Enter open' in t and 'Catalogue Title 07' in t,
               'library-return')
        require(before == {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in books},
                'Library scan or reading modified a fixture')
        target = books[7]
        target.write_bytes(original[target.name].replace(b'Catalogue Title 07', b'Updated Catalogue Title 07'))
        s.send(b'\x1br')
        s.wait(lambda t: 'Updated Catalogue Title 07' in t and 'Ready' in t, 'library-rescan-metadata')
        target.unlink()
        s.send(b'\x1br')
        s.wait(lambda t: '[missing] Updated Catalogue Title 07' in t and 'Ready' in t,
               'library-rescan-missing')
        target.write_bytes(original[target.name])
        s.send(b'\x1bf\x01' + b'\x1b[3~' * len('иванов'))
        s.wait(lambda t: '20 books | 1 folders | Ready' in t, 'library-clear-filter')
        clickCaption(s, 'Folders')
        s.wait(lambda t: 'Folder ' in t, 'library-show-folders')
        rows = s.text().splitlines()
        folder_row = next(index for index, row in enumerate(rows) if 'Folder ' in row)
        folder_column = rows[folder_row].index('Folder ') + len('Folder ') + 2
        s.send(f'\x1b[<0;{folder_column + 1};{folder_row + 1}M\x1b[<0;{folder_column + 1};{folder_row + 1}m'.encode())
        s.send(b'\x01' + str(second_folder.resolve()).encode('utf-8'))
        clickCaption(s, 'Add folder')
        s.wait(lambda t: '121 books | 2 folders | Ready' in t and 'Second Folder Title' in t,
               'library-add-second-folder')
        s.send(b'\x1bn')
        s.wait(lambda t: 'Library 101/121 | Enter open' in t, 'library-next-page')
        s.send(b'\x1bp')
        s.wait(lambda t: 'Library 1/121 | Enter open' in t, 'library-previous-page')
        s.send(b'\x1bfSecond Folder Title')
        s.wait(lambda t: 'Library 1/1 | Enter open' in t and 'Second Folder Title' in t,
               'library-second-folder-filter')
        s.send(b'\x1bOP')
        s.wait(lambda t: 'CATALOGUE BODY 07' in t, 'library-second-folder-back')
        s.send(b'\x1bOP')
        s.wait(lambda t: 'Library 1/1 | Enter open' in t and 'Second Folder Title' in t,
               'library-second-folder-select')
        s.send(b'\r')
        s.wait(lambda t: 'SECOND FOLDER BODY' in t, 'library-second-folder-open')
        require(second_book.read_bytes() == second_bytes, 'Second folder fixture was modified')
        checks += s.checks
    require(before == {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in books},
            'Fixture restoration failed')
    state = evidence / 'library-state'
    state.mkdir()
    with Session(args, evidence, 'library-lazy', plain, state=state) as s:
        s.wait(lambda t: 'TEXT START' in t, 'library-lazy-reading')
        require(not (state / 'library.sqlite').exists(), 'Normal reading opened library database')
        s.send(b'\x1bOP')
        s.wait(lambda t: '0 books | 0 folders | Ready' in t, 'library-lazy-open')
        require((state / 'library.sqlite').exists(), 'Opening library did not create database')
        checks += s.checks
    return checks

class OpdsFixture:
    """Serve original bounded local fixtures; own listener and shutdown only."""
    def __init__(self):
        self.requests = []
        self.lock = threading.Lock()
        fixture = self
        book = book_bytes()
        self.slow_started = threading.Event()
        self.card_delay_started = threading.Event()
        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'
            def log_message(self, *_):
                pass
            def do_GET(self):
                with fixture.lock:
                    fixture.requests.append(self.path)
                path = urllib.parse.urlsplit(self.path).path
                if path == '/delayed-root':
                    time.sleep(2)
                if path == '/slow.fb2':
                    self.send_response(200)
                    self.send_header('Content-Type', 'application/x-fictionbook+xml')
                    self.send_header('Content-Length', str(1024 * 1024))
                    self.end_headers()
                    fixture.slow_started.set()
                    try:
                        for _ in range(1024):
                            self.wfile.write(b'x' * 1024)
                            self.wfile.flush()
                            time.sleep(0.02)
                    except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                        pass
                    return
                if path == '/book.fb2':
                    body, kind, status = book, 'application/x-fictionbook+xml', 200
                elif path in ('/card-cover.png', '/card-delay.png', '/card-bad.png', '/card-missing.png'):
                    if path == '/card-delay.png':
                        fixture.card_delay_started.set()
                        time.sleep(2)
                    if path == '/card-missing.png':
                        body, kind, status = b'Not found', 'text/plain', 404
                    else:
                        body = b'invalid image bytes' if path == '/card-bad.png' else card_png()
                        kind, status = 'image/png', 200
                elif path == '/search-description':
                    body = ('<?xml version="1.0"?><OpenSearchDescription xmlns="http://a9.com/-/spec/opensearch/1.1/">'
                            '<Url type="application/atom+xml" template="/search?q={searchTerms}"/>'
                            '</OpenSearchDescription>').encode('utf-8')
                    kind, status = 'application/opensearchdescription+xml', 200
                elif path == '/missing':
                    body, kind, status = b'Not found', 'text/plain', 404
                else:
                    if path in ('/root', '/root-description', '/delayed-root'):
                        title = 'Fixture Catalogue'
                        links = ('<link rel="search" type="application/atom+xml" href="/search?q={searchTerms}"/>'
                                 '<link rel="next" type="application/atom+xml" href="/page2"/>')
                        entries = ('<entry><id>urn:folder</id><title>Browse Collection</title>'
                                   '<link type="application/atom+xml" href="/listing"/></entry>')
                        if path == '/root-description':
                            links = '<link rel="search" type="APPLICATION/OPENSEARCHDESCRIPTION+XML" href="/search-description"/>'

                    elif path == '/page2':
                        title = 'Second Page'
                        links = '<link rel="previous" type="application/atom+xml" href="/root"/>'
                        entries = '<entry><id>urn:second</id><title>Second Page Entry</title></entry>'
                    elif path == '/card-root':
                        title, links = 'Card Fixture', ''
                        entries = ''
                        for suffix, name in [('cover', 'First Card Book'), ('delay', 'Delayed Card Book'),
                                             ('bad', 'Malformed Card Book'), ('missing', 'Missing Card Book')]:
                            entries += (f'<entry><id>urn:card:{suffix}</id><title>{name}</title>'
                                        '<author><name>Card Author</name></author>'
                                        '<summary type="html">&lt;p&gt;Card description &lt;b&gt;with markup&lt;/b&gt;&lt;/p&gt;</summary>'
                                        f'<link rel="http://opds-spec.org/image" type="image/png" href="/card-{suffix}.png"/>'
                                        '<link rel="http://opds-spec.org/acquisition/open-access" '
                                        'type="application/x-fictionbook+xml" href="/book.fb2"/></entry>')
                    elif path == '/slow-feed':
                        title = 'Slow Fixture'
                        links = ''
                        entries = ('<entry><id>urn:slow</id><title>Slow Book</title>'
                                   '<link rel="http://opds-spec.org/acquisition/open-access" '
                                   'type="application/x-fictionbook+xml" href="/slow.fb2"/></entry>')
                    elif path in ('/listing', '/search'):
                        title = 'Search Results' if path == '/search' else 'Publication List'
                        links = ''
                        entries = ('<entry><id>urn:book:123</id><title>Provider Named Book</title>'
                                   '<author><name>Fixture Author</name></author>'
                                   '<link rel="http://opds-spec.org/acquisition/open-access" '
                                   'type="application/x-fictionbook+xml" href="/book.fb2"/></entry>')
                    else:
                        body, kind, status = b'Not found', 'text/plain', 404
                        self.reply(body, kind, status)
                        return
                    body = ('<?xml version="1.0" encoding="UTF-8"?>'
                            '<feed xmlns="http://www.w3.org/2005/Atom">'
                            f'<id>urn:feed:{path}</id><title>{title}</title>{links}{entries}</feed>').encode('utf-8')
                    kind, status = 'application/atom+xml', 200
                self.reply(body, kind, status)
            def reply(self, body, kind, status):
                self.send_response(status)
                self.send_header('Content-Type', kind)
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                try:
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError):
                    pass
        class Server(http.server.ThreadingHTTPServer):
            def handle_error(self, request, address):
                if isinstance(sys.exc_info()[1], (BrokenPipeError, ConnectionResetError, ConnectionAbortedError)):
                    return
                super().handle_error(request, address)
        self.server = Server(('127.0.0.1', 0), Handler)
        self.server.daemon_threads = True
        self.server.block_on_close = False
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.url = f'http://127.0.0.1:{self.server.server_port}'
    def __enter__(self):
        self.thread.start()
        return self
    def __exit__(self, *_):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=5)
        if self.thread.is_alive():
            raise AssertionError('Owned OPDS fixture did not stop')


def clickCaption(session, caption, line_contains=None):
    session.idle()
    rows = session.text().splitlines()
    row = next((index for index, value in enumerate(rows) if caption in value and
                (line_contains is None or line_contains in value)), None)
    if row is None:
        raise AssertionError('Missing control: ' + caption + '\n' + session.text())
    column = rows[row].index(caption) + len(caption) // 2
    session.send(f'\x1b[<0;{column + 1};{row + 1}M\x1b[<0;{column + 1};{row + 1}m'.encode())
    session.idle()



def waitSettled(session, predicate, label):
    """Require the requested modal to remain visible after output settles."""
    deadline = time.monotonic() + 8
    while True:
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise AssertionError('Timed out waiting for settled ' + label + '; screen:\n' + session.text())
        session.child.wait(predicate, label, timeout=remaining)
        session.child.settle()
        current = session.text()
        if predicate(current) and time.monotonic() <= deadline:
            session.capture(label)
            return current



def appearanceBounds(rows):
    titles = [(y, match.start()) for y, row in enumerate(rows)
              for match in re.finditer(r'Appearance(?!\.)', row)]
    if len(titles) != 1:
        raise AssertionError('Appearance dialog is missing or ambiguous')
    start, title_column = titles[0]
    if '[ Appearance ]' in rows[start]:
        left = rows[start].rfind('╭', 0, title_column)
        right = rows[start].find('╮', title_column + len('Appearance'))
    else:
        left = rows[start].rfind('│', 0, title_column)
        right = rows[start].find('│', title_column + len('Appearance'))
    if left < 0 or right <= left + 1:
        raise AssertionError('Appearance dialog horizontal bounds are missing')
    ends = [y for y in range(start + 1, len(rows)) if '[ Cancel ]' in rows[y][left + 1:right]]
    if len(ends) != 1 or not any('[ Apply ]' in rows[y][left + 1:right] for y in range(start + 1, ends[0])):
        raise AssertionError('Appearance dialog actions are missing or ambiguous')
    return start, ends[0], left + 1, right


def clickAppearanceChoice(session, caption, initial_mode):
    """Validate one modal snapshot and click its unique choice once."""
    session.idle()
    screen = session.observe()
    rows = [''.join(row) for row in screen.grid]
    start, end, left, right = appearanceBounds(rows)
    anchor = 'Preview dialog colors.'
    preview_rows = [y for y in range(start + 1, end) if anchor in rows[y][left:right]]
    if not preview_rows:
        raise AssertionError('Appearance preview is missing')
    y = preview_rows[0]
    initial = ('#4c4f69', '#eff1f5') if initial_mode == 'light' else ('#d8dee9', '#2e3440')
    if screen.colors[y][rows[y].index(anchor, left, right)][:2] != initial:
        raise AssertionError('Appearance initial palette changed before click')
    matches = [(y, rows[y].index(caption, left, right)) for y in range(start + 1, end) if caption in rows[y][left:right]]
    if len(matches) != 1 or rows[matches[0][0]][left:right].count(caption) != 1:
        raise AssertionError('Appearance choice is missing or ambiguous: ' + caption)
    row, column = matches[0]
    column += len(caption) // 2
    session.send(f'\x1b[<0;{column + 1};{row + 1}M\x1b[<0;{column + 1};{row + 1}m'.encode())
    session.idle()


def waitPreviewPalette(session, mode, label):
    """Observe the selected preview colors in the still-open Appearance dialog."""
    expected = ('#4c4f69', '#eff1f5') if mode == 'light' else ('#d8dee9', '#2e3440')
    deadline = time.monotonic() + 8
    while time.monotonic() < deadline:
        if hasattr(session.child, 'pump'):
            session.child.pump(0)
        screen = session.observe()
        rows = [''.join(row) for row in screen.grid]
        try:
            start, end, left, right = appearanceBounds(rows)
        except AssertionError:
            start, end, left, right = 0, 0, 0, 0
        for y in range(start + 1, end):
            anchor = 'Preview dialog colors.'
            if anchor in rows[y][left:right] and screen.colors[y][rows[y].index(anchor, left, right)][:2] == expected:
                session.capture(label, screen=screen)
                return
        time.sleep(0.05)
    raise AssertionError('Timed out waiting for preview palette ' + mode + '; screen:\n' + session.text())


def clickDialogControl(session, caption, line_contains=None):
    """Click an SDK chooser control inside the visible modal."""
    session.idle()
    rows = session.text().splitlines()
    start = next((index for index, row in enumerate(rows)
                  if '[ Open book ]' in row or 'Select directory' in row), None)
    if start is None:
        raise AssertionError('Chooser title is missing\n' + session.text())
    end = next((index for index in range(start + 1, len(rows)) if 'Cancel' in rows[index]), None)
    if end is None:
        raise AssertionError('Chooser action row is missing\n' + session.text())
    pattern = re.compile(r'(?<!\w)' + re.escape(caption) + r'(?!\w)')
    for row in range(start + 1, end + 1):
        match = pattern.search(rows[row])
        if match and (line_contains is None or line_contains in rows[row]):
            column = match.start() + len(caption) // 2
            session.send(f'\x1b[<0;{column + 1};{row + 1}M\x1b[<0;{column + 1};{row + 1}m'.encode())
            session.idle()
            return
    raise AssertionError('Missing chooser control: ' + caption + '\n' + session.text())


def editField(session, label, value, old=''):
    rows = session.text().splitlines()
    row = next(index for index, text in enumerate(rows)
               if text.lstrip() == label or text.lstrip().startswith(label + ' '))
    column = rows[row].index(label) + len(label) + 3
    session.send(f'\x1b[<0;{column + 1};{row + 1}M\x1b[<0;{column + 1};{row + 1}m'.encode())
    session.idle()
    session.send(b'\x01' + b'\x1b[3~' * len(old) + value.encode('utf-8'))
    session.idle()


def catalogueRows(state):
    with sqlite3.connect(f'{(state / "library.sqlite").as_uri()}?mode=ro', uri=True) as db:
        return db.execute('SELECT id, url, title FROM saved_catalogues ORDER BY id').fetchall()


def card_png():
    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data))
    width, height = 320, 480
    pixels = b''.join(b'\x00' + b'\x30\x90\xd0' * width for _ in range(height))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(pixels)) + chunk(b'IEND', b''))


def rightClickCaption(session, caption):
    session.idle()
    rows = session.text().splitlines()
    row = next(i for i, value in enumerate(rows) if caption in value)
    column = rows[row].index(caption) + len(caption) // 2
    session.send(f'\x1b[<2;{column + 1};{row + 1}M\x1b[<2;{column + 1};{row + 1}m'.encode())


def checkCardSections(session, label):
    """Check a settled initial card with visible metadata/description; read captured cells only."""
    from native_smoke import require
    waitSettled(session, lambda text: 'Back to list' in text and 'Description' in text and 'Formats:' in text,
                label + '-content-ready')
    screen = session.observe()
    lines = [''.join(row) for row in screen.grid]
    toolbar = next(index for index, line in enumerate(lines) if 'Back to list' in line)
    description = next(index for index, line in enumerate(lines) if 'Description' in line)
    fields = [index for index, line in enumerate(lines) if any(name in line for name in ('Author:', 'Formats:', 'Language:'))]
    require(fields, 'Card metadata missing')
    rules = [index for index, line in enumerate(lines)
             if sum(character in '─━═-' for character in line) >= screen.columns - 2]
    require(any(toolbar < index < min(fields) for index in rules), 'Card actions are not separated from content')
    require(not lines[description - 1].strip(' │>'), 'Description is attached to bibliographic fields')
    session.capture(label)


def details(args, evidence, plain):
    from native_smoke import require
    folder = evidence / 'details-books'
    folder.mkdir()
    state = evidence / 'details-state'
    encoded = base64.b64encode(card_png()).decode('ascii')
    book = folder / 'opaque.fb2'
    annotation = ''.join(f'<p>Local annotation text {index:02d} with useful context.</p>' for index in range(45))
    book.write_text('<?xml version="1.0" encoding="UTF-8"?>'
                    '<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0" '
                    'xmlns:l="http://www.w3.org/1999/xlink"><description><title-info>'
                    '<author><first-name>Local</first-name><last-name>Author</last-name></author>'
                    '<book-title>Local Details Book</book-title>'
                    f'<annotation>{annotation}</annotation>'
                    '<coverpage><image l:href="#cover"/></coverpage><lang>en</lang></title-info>'
                    '</description><body><section><p>LOCAL DETAILS BODY</p></section></body>'
                    f'<binary id="cover" content-type="image/png">{encoded}</binary></FictionBook>', encoding='utf-8')
    original = book.read_bytes()
    checks = []
    with Session(args, evidence, 'details-local', plain, columns=80, theme='light', state=state,
                 extra_args=['--library-root', folder]) as s:
        s.wait(lambda t: 'Local Details Book' in t and 'Ready' in t, 'details-local-list')
        s.send(b'\x1bi')
        s.wait(lambda t: 'Local Details Book' in t and 'Local annotation text' in t and 'Open book' in t,
               'details-local-card-light-80')
        checkCardSections(s, 'details-local-sections')
        require('Author: Local Author' in s.text() and 'Formats: FB2' in s.text(), 'Local card metadata missing')
        s.send(b' ' + b'\x1b[6~' * 3)
        s.wait(lambda t: 'Local annotation text 44' in t, 'details-local-scroll')
        require('LOCAL DETAILS BODY' not in s.text(), 'Card scrolling changed the reading view')
        s.send(b'\x1b[H')
        s.send(b'\t\x1b[Z')
        s.send(b'\x1b')
        s.wait(lambda t: 'Library 1/1' in t and 'Local Details Book' in t, 'details-local-escape-back')
        rightClickCaption(s, 'Local Details Book')
        s.wait(lambda t: 'Local annotation text' in t and 'Back to list' in t, 'details-local-right-click')
        s.resize(144, 32)
        s.wait(lambda t: 'Local annotation text' in t and 'Open book' in t, 'details-local-resize')
        s.send(b'\x1bOP')
        s.wait(lambda t: 'Library 1/1' in t, 'details-local-f1-back')
        for iteration in range(10):
            s.send(b'\x1bi')
            s.wait(lambda t: 'Local annotation text' in t and 'Back to list' in t,
                   f'details-local-reopen-loop-{iteration + 1}')
            s.send(b'\x1b')
            s.wait(lambda t: 'Library 1/1' in t, f'details-local-close-loop-{iteration + 1}')
        s.send(b'\x1bi')
        s.wait(lambda t: 'Local annotation text' in t, 'details-local-reopen')
        s.send(b'\x1b')
        s.wait(lambda t: 'Library 1/1' in t, 'details-local-card-only-back')
        checks += s.checks
    recent = state / 'recent.xml'
    require(not recent.exists() or 'Local Details Book' not in recent.read_text(encoding='utf-8'),
            'Card-only viewing added the local book to recent books')
    for path in state.glob('*.xml'):
        require(str(book.resolve()) not in path.read_text(encoding='utf-8'),
                'Card-only viewing created a reading position or recent-book entry')
    with Session(args, evidence, 'details-local-open', plain, columns=80, theme='light', state=state,
                 extra_args=['--library-root', folder]) as s:
        s.wait(lambda t: 'Local Details Book' in t and 'Ready' in t, 'details-local-open-list')
        s.send(b'\x1bi')
        s.wait(lambda t: 'Local annotation text' in t, 'details-local-open-card')
        s.send(b'\r')
        s.wait(lambda t: 'LOCAL DETAILS BODY' in t, 'details-local-enter-opens')
        checks += s.checks
    require(book.read_bytes() == original, 'Reading the local card changed the fixture')
    with OpdsFixture() as server:
        with Session(args, evidence, 'details-opds', None, columns=144, theme='dark',
                     extra_args=['--opds', server.url + '/card-root', '--download-dir', evidence / 'details-downloads']) as s:
            s.wait(lambda t: 'First Card Book' in t and 'Delayed Card Book' in t, 'details-opds-list-dark-144')
            with server.lock:
                require(not any('/card-cover.png' in x or '/book.fb2' in x for x in server.requests),
                        'Listing requested a cover or book')
            s.send(b'\x1bi')
            s.wait(lambda t: 'Card description' in t and 'Choose format' in t, 'details-opds-card')
            checkCardSections(s, 'details-opds-sections')
            require('Card Author' in s.text() and 'Formats: FB2' in s.text(), 'Provider card metadata missing')
            with server.lock:
                require('/book.fb2' not in server.requests, 'Opening details downloaded the book')
            s.send(b'\x1b')
            s.wait(lambda t: 'Delayed Card Book' in t and 'Details' in t, 'details-opds-back')
            s.send(b'\x1b[B')
            s.idle()
            s.send(b'\x1bi')
            s.wait(lambda t: 'Delayed Card Book' in t and 'Back to list' in t, 'details-opds-delayed')
            require(server.card_delay_started.wait(5), 'Delayed cover request did not start')
            s.send(b'\x1b')
            s.wait(lambda t: 'First Card Book' in t and 'Delayed Card Book' in t, 'details-opds-cancel-cover')
            time.sleep(2.2)
            s.idle()
            require('Back to list' not in s.text(), 'Late cover reopened a dismissed card')
            s.send(b'\x1b[B')
            s.idle()
            s.send(b'\x1bi')
            s.wait(lambda t: 'Malformed Card Book' in t and 'Choose format' in t, 'details-malformed-cover')
            s.send(b'\x1b')
            s.wait(lambda t: 'Missing Card Book' in t and 'Details' in t, 'details-malformed-back')
            s.send(b'\x1b[B')
            s.idle()
            s.send(b'\x1bi')
            s.wait(lambda t: 'Missing Card Book' in t and '404' in t, 'details-missing-cover')
            s.send(b'\x1b')
            s.wait(lambda t: 'First Card Book' in t and 'Details' in t, 'details-missing-back')
            s.send(b'\x1b[A\x1b[A')
            s.idle()
            s.send(b'\x1b[A')
            s.idle()
            s.send(b'\x1bi')
            s.wait(lambda t: 'Choose format' in t and 'Card description' in t, 'details-opds-reopen')
            s.send(b'\r')
            s.wait(lambda t: 'Download FB2' in t, 'details-opds-choose-format')
            with server.lock:
                require('/book.fb2' not in server.requests, 'Choosing format downloaded the book')
            s.send(b'\x1bi')
            s.wait(lambda t: '[ Download FB2 ]' in t and 'Card description' in t, 'details-opds-download-card')
            with server.lock:
                require('/book.fb2' not in server.requests, 'Opening a format card downloaded the book')
            s.send(b'\r')
            s.wait(lambda t: 'OPDS ORIGINAL READING BODY' in t, 'details-opds-download-primary')
            checks += s.checks
        with Session(args, evidence, 'details-no-images', None, columns=80, theme='light',
                     extra_args=['--opds', server.url + '/card-root', '--no-images']) as s:
            s.wait(lambda t: 'First Card Book' in t, 'details-no-images-list')
            with server.lock:
                count = server.requests.count('/card-cover.png')
            s.send(b'\x1bi')
            s.wait(lambda t: 'Card description' in t and 'Choose format' in t, 'details-no-images-card')
            s.idle()
            with server.lock:
                require(server.requests.count('/card-cover.png') == count, '--no-images fetched a cover')
            checks += s.checks
    return checks


def opds(args, evidence, plain):
    from native_smoke import require
    checks = []
    with OpdsFixture() as server:
        state = evidence / 'opds-state'
        downloads = evidence / 'opds-downloads'
        with Session(args, evidence, 'opds-lazy', plain) as s:
            s.wait(lambda t: 'TEXT START' in t, 'opds-normal-reading')
            with server.lock:
                require(not server.requests, 'Normal reading contacted the OPDS fixture')
            checks += s.checks
        with Session(args, evidence, 'opds-cancel-initial', None, columns=80, rows=32, theme='light',
                     extra_args=['--opds', server.url + '/delayed-root']) as s:
            s.wait(lambda t: 'Cancel' in t and 'Local books' in t,
                   'opds-initial-cancel-light-80')
            clickCaption(s, 'Cancel', 'Local books')
            s.wait(lambda t: 'cancelled' in t.lower(), 'opds-initial-cancelled')
            checks += s.checks
        with Session(args, evidence, 'opds-browse', None, state=state,
                     extra_args=['--opds', server.url + '/root', '--download-dir', downloads]) as s:
            s.wait(lambda t: 'Fixture Catalogue' in t and 'Browse Collection' in t, 'opds-root')
            clickCaption(s, 'Next')
            s.wait(lambda t: 'Second Page' in t and 'Second Page Entry' in t, 'opds-next-page')
            clickCaption(s, 'Previous')
            s.wait(lambda t: 'Fixture Catalogue' in t and 'Browse Collection' in t, 'opds-previous-page')
            clickCaption(s, 'Browse Collection')
            s.wait(lambda t: 'Publication List' in t and 'Provider Named Book' in t, 'opds-navigation')
            s.send(b'\r')
            s.wait(lambda t: 'Download FB2' in t, 'opds-formats')
            s.send(b'\r')
            s.wait(lambda t: 'OPDS ORIGINAL READING BODY' in t, 'opds-download-open')
            s.send(b'\x1bOP')
            s.wait(lambda t: 'Open FB2' in t, 'opds-return-to-catalogue')
            clickCaption(s, 'Local books')
            s.wait(lambda t: 'Provider Named Book' in t and 'books |' in t and 'OPDS |' not in t, 'opds-local-metadata')
            clickCaption(s, 'Provider Named Book')
            s.wait(lambda t: 'OPDS ORIGINAL READING BODY' in t, 'opds-local-metadata-open')
            checks += s.checks
        files = [p for p in downloads.iterdir() if p.is_file()]
        require(len(files) == 1 and files[0].suffix == '.fb2', 'Expected one published download and no partials')
        require(files[0].name != 'Provider Named Book.fb2', 'Provider title used as a filesystem name')
        require(files[0].read_bytes() == book_bytes(), 'Downloaded bytes differ from fixture')
        # A separate, persistent catalogue exercises the manager without Internet access.
        manager_state = evidence / 'opds-manager-state'
        root_url, other_url = server.url + '/root', server.url + '/listing'
        changed_url = server.url + '/root-description'
        with server.lock:
            requests_before = len(server.requests)
        with Session(args, evidence, 'opds-manager-create', plain, columns=80, rows=32,
                     state=manager_state, theme='light') as s:
            s.wait(lambda t: 'TEXT START' in t, 'manager-reading')
            s.send(b'\x1bo')
            s.wait(lambda t: 'No catalogues yet' in t and 'New' in t and 'Save' not in t, 'manager-empty-light-80')
            clickCaption(s, 'New')
            editField(s, 'Name', 'My books')
            editField(s, 'URL', root_url)
            s.send(b'\r')
            s.wait(lambda t: 'My books | ' + root_url in t, 'manager-save-offline')
            clickCaption(s, 'New')
            editField(s, 'Name', 'Other books')
            editField(s, 'URL', other_url)
            s.send(b'\r')
            s.wait(lambda t: 'Other books | ' + other_url in t, 'manager-second-offline')
            checks += s.checks
        with server.lock:
            require(len(server.requests) == requests_before, 'Saving catalogue bookmarks contacted server')
        original_rows = catalogueRows(manager_state)
        require(len(original_rows) == 2, 'Expected two persistent catalogue bookmarks')
        with Session(args, evidence, 'opds-manager-edit', plain, columns=144, rows=32,
                     state=manager_state, theme='dark') as s:
            s.wait(lambda t: 'TEXT START' in t, 'manager-restart-reading')
            s.send(b'\x1bo')
            s.wait(lambda t: 'My books | ' + root_url in t and 'Other books | ' + other_url in t,
                   'manager-reopen-dark-144')
            clickCaption(s, 'Edit')
            editField(s, 'Name', 'Personal library', 'My books')
            clickCaption(s, 'Save')
            s.wait(lambda t: 'Personal library | ' + root_url in t, 'manager-rename')
            clickCaption(s, 'Personal library | ' + root_url)
            clickCaption(s, 'Open', 'New')
            s.wait(lambda t: 'Fixture Catalogue' in t and 'Browse Collection' in t, 'manager-open-saved')
            clickCaption(s, 'Catalogues')
            s.wait(lambda t: 'Personal library | ' + root_url in t, 'manager-name-preserved-after-connect')
            clickCaption(s, 'Other books | ' + other_url)
            clickCaption(s, 'Edit')
            editField(s, 'URL', changed_url, other_url)
            clickCaption(s, 'Save')
            s.wait(lambda t: 'Other books | ' + changed_url in t, 'manager-edit-url')
            clickCaption(s, 'Personal library | ' + root_url)
            clickCaption(s, 'Edit')
            editField(s, 'URL', changed_url, root_url)
            clickCaption(s, 'Save')
            s.wait(lambda t: 'already' in t.lower() or 'unique' in t.lower() or 'exists' in t.lower(),
                   'manager-collision')
            checks += s.checks
        collision_rows = catalogueRows(manager_state)
        require(collision_rows == [(original_rows[0][0], root_url, 'Personal library'),
                                   (original_rows[1][0], changed_url, 'Other books')],
                'Rename changed ID or duplicate URL changed a stored bookmark')

        with Session(args, evidence, 'opds-manager-memory', plain) as s:
            s.wait(lambda t: 'TEXT START' in t, 'manager-memory-reading')
            s.send(b'\x1bo')
            s.wait(lambda t: 'No catalogues yet' in t, 'manager-memory-empty')
            clickCaption(s, 'New')
            editField(s, 'Name', 'Temporary')
            editField(s, 'URL', root_url)
            s.send(b'\r')
            s.wait(lambda t: 'Temporary | ' + root_url in t, 'manager-memory-save')
            checks += s.checks
        with Session(args, evidence, 'opds-manager-memory-restart', plain) as s:
            s.wait(lambda t: 'TEXT START' in t, 'manager-memory-restart-reading')
            s.send(b'\x1bo')
            s.wait(lambda t: 'No catalogues yet' in t and 'Temporary | ' not in t, 'manager-memory-not-persisted')
            checks += s.checks

        # Remove the root bookmark after a download; the imported publication and its source stay intact.
        with sqlite3.connect(f'{(state / "library.sqlite").as_uri()}?mode=ro', uri=True) as db:
            origins_before = db.execute('SELECT * FROM source_origins ORDER BY publication, id').fetchall()
            acquisitions_before = db.execute('SELECT * FROM opds_acquisitions ORDER BY publication').fetchall()
        with Session(args, evidence, 'opds-manager-remove', plain, state=state) as s:
            s.wait(lambda t: 'TEXT START' in t, 'manager-remove-reading')
            s.send(b'\x1bo')
            s.wait(lambda t: 'Fixture Catalogue | ' + root_url in t, 'manager-remove-list')
            clickCaption(s, 'Remove', 'Open')
            s.wait(lambda t: 'Fixture Catalogue | ' + root_url not in t, 'manager-remove-bookmark')
            clickCaption(s, 'Local books')
            s.wait(lambda t: 'Provider Named Book' in t, 'manager-remove-keeps-book')
            checks += s.checks
        with sqlite3.connect(f'{(state / "library.sqlite").as_uri()}?mode=ro', uri=True) as db:
            require(db.execute('SELECT * FROM source_origins ORDER BY publication, id').fetchall() == origins_before,
                    'Removing a bookmark changed source provenance')
            require(db.execute('SELECT * FROM opds_acquisitions ORDER BY publication').fetchall() == acquisitions_before,
                    'Removing a bookmark changed acquisitions')
        require(files[0].read_bytes() == book_bytes(), 'Removing a bookmark changed downloaded bytes')
        with Session(args, evidence, 'opds-search', None, state=state,
                     extra_args=['--opds', server.url + '/root', '--download-dir', downloads]) as s:
            s.wait(lambda t: 'Fixture Catalogue' in t and 'Browse Collection' in t, 'opds-search-root')
            clickCaption(s, 'Browse Collection')
            s.wait(lambda t: 'Publication List' in t, 'opds-search-child')
            s.send(b'\x1bf' + 'ёж & tea'.encode('utf-8') + b'\r')
            s.wait(lambda t: 'Search Results' in t and 'Provider Named Book' in t, 'opds-search-results')
            clickCaption(s, 'Catalogues')
            s.wait(lambda t: 'Fixture Catalogue' in t, 'opds-saved-catalogue')
            clickCaption(s, 'Fixture Catalogue', '│')
            s.send(b'\r')
            s.wait(lambda t: 'Fixture Catalogue' in t and 'Browse Collection' in t, 'opds-reopen-saved')
            checks += s.checks
        with Session(args, evidence, 'opds-search-description', None, state=state, theme='light',
                     extra_args=['--opds', server.url + '/root-description']) as s:
            s.wait(lambda t: 'Fixture Catalogue' in t and 'Browse Collection' in t, 'opds-description-root')
            clickCaption(s, 'Browse Collection')
            s.wait(lambda t: 'Publication List' in t, 'opds-description-child')
            s.send(b'\x1bf' + 'ёж & tea'.encode('utf-8') + b'\r')
            s.wait(lambda t: 'Search Results' in t and 'Provider Named Book' in t, 'opds-description-results')
            checks += s.checks
        with Session(args, evidence, 'opds-http-error', None, state=state,
                     extra_args=['--opds', server.url + '/missing', '--download-dir', downloads]) as s:
            s.wait(lambda t: '404' in t, 'opds-404')
            checks += s.checks
        before_files = {p.name for p in downloads.iterdir()}
        with Session(args, evidence, 'opds-cancel', None, state=state,
                     extra_args=['--opds', server.url + '/slow-feed', '--download-dir', downloads]) as s:
            s.wait(lambda t: 'Slow Fixture' in t and 'Slow Book' in t, 'opds-slow-feed')
            s.send(b'\r')
            s.wait(lambda t: 'Download FB2' in t, 'opds-slow-format')
            s.send(b'\r')
            require(server.slow_started.wait(5), 'Slow fixture download did not start')
            clickCaption(s, 'Cancel')
            s.wait(lambda t: 'cancelled' in t.lower(), 'opds-cancelled')
            checks += s.checks
        require({p.name for p in downloads.iterdir()} == before_files, 'Cancelled download left a partial file')
        with server.lock:
            requested = list(server.requests)
        require('/root' in requested and '/listing' in requested and '/book.fb2' in requested
                and any(path.startswith('/search?q=%D1%91%D0%B6%20%26%20tea') for path in requested),
                'Expected explicit browsing and download requests')
        with Session(args, evidence, 'opds-no-directory', None,
                     extra_args=['--opds', server.url + '/listing']) as s:
            s.wait(lambda t: 'Publication List' in t and 'Provider Named Book' in t, 'opds-no-directory-feed')
            s.send(b'\r')
            s.wait(lambda t: 'Download FB2' in t, 'opds-no-directory-format')
            s.send(b'\r')
            s.wait(lambda t: '--download-dir' in t, 'opds-no-directory-error')
            checks += s.checks
        isolated_downloads = evidence / 'opds-no-state-downloads'
        with Session(args, evidence, 'opds-no-state', None,
                     extra_args=['--opds', server.url + '/listing', '--download-dir', isolated_downloads]) as s:
            s.wait(lambda t: 'Publication List' in t and 'Provider Named Book' in t, 'opds-no-state-feed')
            s.send(b'\r')
            s.wait(lambda t: 'Download FB2' in t, 'opds-no-state-format')
            s.send(b'\r')
            s.wait(lambda t: 'OPDS ORIGINAL READING BODY' in t, 'opds-no-state-download')
            s.send(b'\x1bOP')
            s.wait(lambda t: 'Open FB2' in t, 'opds-no-state-return')
            clickCaption(s, 'Local books')
            s.wait(lambda t: 'Provider Named Book' in t and 'books |' in t and 'OPDS |' not in t, 'opds-no-state-local-metadata')
            clickCaption(s, 'Provider Named Book')
            s.wait(lambda t: 'OPDS ORIGINAL READING BODY' in t, 'opds-no-state-local-metadata-open')
            checks += s.checks
    # Keep the shared OPDS entry point authoritative for release/PR UI qualification.
    # The standalone driver expands the matrix; this compact subset avoids repeating it here.
    from opds_navigation_smoke import regression
    checks += regression(args, evidence)
    from library_rows_smoke import remote as library_rows
    checks += library_rows(args, evidence, 'dark', 48)['checks']
    from opds_acquisition_smoke import cached_acquisition
    checks += cached_acquisition(args, evidence, 'dark', 48, storage_fault=True)['checks']
    return checks



def ux(args, evidence, plain, toc):
    """Qualify task-focused chrome rather than merely counting hidden controls."""
    from native_smoke import require, reading_mark
    checks = []
    second = evidence / 'Книга второй.txt'
    second.write_text('UX SECOND BOOK\n\n' + ''.join(f'UX paragraph {i:03d}.\n\n' for i in range(80)), encoding='utf-8')
    for columns, rows, mode in [(48, 20, 'dark'), (80, 32, 'light'), (144, 32, 'dark')]:
        name = f'ux-reading-{mode}-{columns}'
        with Session(args, evidence, name, plain, columns=columns, rows=rows, theme=mode) as s:
            s.wait(lambda t: 'TEXT START' in t and reading_mark(t) == (1, 0), 'ux-clean-start')
            require('Menu / Tab focus' not in s.text() and 'Path ' not in s.text(),
                    'Initial reading exposes administrative controls')
            require('[ Menu' in s.text(), f'The reading menu is not discoverable at {columns} columns')
            for caption in ('Open', 'Library', 'Commands'):
                require(f'[ {caption} ]' not in s.text(), f'Quiet reading retained a redundant header action: {caption}')
            clickCaption(s, '[ Menu')
            s.wait(lambda t: 'Menu / Tab focus' in t and 'Open book' in t, 'ux-mouse-commands')
            s.send(b'\x1bOQ')
            s.wait(lambda t: 'Menu / Tab focus' not in t and reading_mark(t) == (1, 0), 'ux-command-return')
            menuAction(s, 'Open book', 'ux-menu-open')
            s.wait(lambda t: '[ Open book ]' in t and 'Up' in t, 'ux-mouse-open')
            before = reading_mark(s.text())
            # Reader shortcuts and mouse wheel must stay inside the modal.
            s.send(b'\x1bOS\x1b[20~\x1bOP\x1b[<65;2;10M')
            s.idle()
            require('[ Open book ]' in s.text() and reading_mark(s.text()) == before,
                    'Modal allowed background navigation or library shortcuts')
            replaceDialogPath(s, 'UNSAVED UX PATH')
            s.wait(lambda t: 'UNSAVED UX PATH' in t, 'ux-path-draft')
            s.send(b'\x1b')
            s.wait(lambda t: '[ Open book ]' not in t and reading_mark(t) == (1, 0), 'ux-path-cancel')
            s.send(b'\x1b[B')
            s.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0), 'ux-cancel-restores-reading-focus')
            before = reading_mark(s.text())
            s.send(b'\x0f')
            s.wait(lambda t: '[ Open book ]' in t and 'Up' in t, 'ux-reopen-dialog')
            s.resize(144 if columns < 144 else 80, rows)
            s.wait(lambda t: '[ Open book ]' in t, 'ux-resize-open-dialog')
            s.send(b'\x1b')
            s.wait(lambda t: '[ Open book ]' not in t and reading_mark(t) == before, 'ux-cancel-preserves-position')
            s.send(b'\x0f')
            waitSettled(s, lambda t: '[ Open book ]' in t and 'Up' in t, 'ux-reopen-for-selection')
            replaceDialogPath(s, second.resolve())
            # Observe the typed native path before committing the modal.
            waitSettled(s, lambda t: any('Path' in row and second.name in row
                                        for row in t.splitlines()), 'ux-unicode-path-entry-ready')
            s.send(b'\r')
            s.wait(lambda t: 'UX SECOND BOOK' in t and '[ Open book ]' not in t,
                   'ux-open-unicode-native-path')
            s.resize(columns, rows)
            s.wait(lambda t: 'UX SECOND BOOK' in t and 'Menu / Tab focus' not in t,
                   'ux-resize-keeps-clean-reading')
            checks += s.checks

    with Session(args, evidence, 'ux-filesystem-roots', plain, columns=80, rows=24) as s:
        s.wait(lambda t: 'TEXT START' in t, 'ux-roots-start')
        s.send(b'\x0f')
        s.wait(lambda t: '[ Open book ]' in t and 'Up' in t, 'ux-roots-open')
        clickDialogControl(s, 'Drives' if os.name == 'nt' else 'Root')
        root_label = '+ ' + (plain.resolve().anchor if os.name == 'nt' else '/')
        s.wait(lambda t: root_label in t, 'ux-roots-listed')
        clickCaption(s, root_label)
        s.send(b'\r')
        s.wait(lambda t: root_label not in t and '[ Open book ]' in t, 'ux-root-entered')
        clickDialogControl(s, 'Up')
        s.wait(lambda t: root_label in t, 'ux-root-parent-locations')
        s.send(b'\x1b')
        s.wait(lambda t: '[ Open book ]' not in t and 'TEXT START' in t, 'ux-roots-cancel-keeps-book')
        checks += s.checks

    with Session(args, evidence, 'ux-narrow-contents-path', toc, columns=48, rows=20) as s:
        s.wait(lambda t: 'READING CHAPTER 00' in t, 'ux-narrow-contents-start')
        s.send(b'\x1bOS')
        s.wait(lambda t: '1/35 | Enter read' in t and 'READING CHAPTER' not in t, 'ux-narrow-contents-visible')
        s.send(b'\x0f')
        s.wait(lambda t: '[ Open book ]' in t, 'ux-narrow-contents-path')
        s.send(b'\x1b')
        s.wait(lambda t: '1/35 | Enter read' in t and '[ Open book ]' not in t,
               'ux-narrow-path-restores-visible-contents')
        s.send(b'\x1b[B\r')
        s.wait(lambda t: 'READING CHAPTER 01' in t, 'ux-narrow-restored-contents-activates')
        checks += s.checks

    list_folder = evidence / 'ux-list-fixtures'
    list_folder.mkdir()
    list_plain = list_folder / 'start.txt'
    list_plain.write_bytes(plain.read_bytes())
    list_second = list_folder / 'second.text'
    list_second.write_bytes(second.read_bytes())
    with Session(args, evidence, 'ux-list-selection', list_plain, columns=80, rows=32) as s:
        s.wait(lambda t: 'TEXT START' in t, 'ux-list-start')
        s.send(b'\x0f')
        s.wait(lambda t: '[ Open book ]' in t and list_second.name in t, 'ux-list-visible')
        clickCaption(s, list_second.name)
        clickDialogControl(s, 'Open', line_contains='Cancel')
        s.wait(lambda t: 'UX SECOND BOOK' in t and '[ Open book ]' not in t, 'ux-list-open')
        checks += s.checks

    browse_folder = evidence / 'Каталог книг'
    browse_folder.mkdir()
    selected_folder = browse_folder / 'BROWSE TARGET DIRECTORY'
    selected_folder.mkdir()
    (selected_folder / 'browse.fb2').write_bytes(book_bytes().replace(b'Embedded Other Title', b'Browse Folder Book'))
    (browse_folder / 'parent.fb2').write_bytes(book_bytes().replace(b'Embedded Other Title', b'Parent Folder Book'))
    with Session(args, evidence, 'ux-folder-chooser', plain, columns=80, rows=32) as s:
        s.wait(lambda t: 'TEXT START' in t, 'ux-folder-start')
        menuAction(s, 'Library', 'ux-menu-library')
        s.wait(lambda t: '0 books | 0 folders | Ready' in t, 'ux-folder-empty')
        clickCaption(s, 'Folders')
        s.wait(lambda t: 'Folder ' in t and 'Browse' in t, 'ux-folder-controls')
        clickCaption(s, 'Browse')
        s.wait(lambda t: 'Select directory' in t and 'Up' in t, 'ux-folder-browse')
        s.send(b'\x1b')
        s.wait(lambda t: 'Select directory' not in t and '0 books | 0 folders | Ready' in t,
               'ux-folder-cancel-no-root')
        clickCaption(s, 'Browse')
        s.wait(lambda t: 'Select directory' in t and 'Up' in t, 'ux-folder-reopen')
        replaceDialogPath(s, browse_folder.resolve())
        s.send(b'\r')
        s.wait(lambda t: 'Select directory' in t and 'BROWSE TARGET DIRECTORY' in t, 'ux-folder-navigate')
        clickDialogControl(s, 'Current folder')
        s.wait(lambda t: 'Select directory' not in t and '0 books | 0 folders | Ready' in t,
               'ux-folder-selected-not-added')
        clickCaption(s, 'Add folder')
        s.wait(lambda t: '2 books | 1 folders | Ready' in t and 'Browse Folder Book' in t and 'Parent Folder Book' in t,
               'ux-folder-explicit-add')
        checks += s.checks

    folder = evidence / 'ux-card-folder'
    folder.mkdir()
    card_book = folder / 'card.fb2'
    card_book.write_bytes(book_bytes().replace(b'Embedded Other Title', b'UX Card Book'))
    with Session(args, evidence, 'ux-folders-card-back', None, columns=80, rows=32,
                 extra_args=['--library-root', folder]) as s:
        s.wait(lambda t: 'UX Card Book' in t and 'Ready' in t, 'ux-folders-card-list')
        clickCaption(s, 'Folders')
        s.wait(lambda t: 'Folder ' in t, 'ux-folders-card-admin')
        s.send(b'\x1bi')
        s.wait(lambda t: 'Back to list' in t and 'UX Card Book' in t, 'ux-folders-card-open')
        s.send(b'\x1b')
        s.wait(lambda t: 'Back to list' not in t and 'UX Card Book' in t and
               'Folder ' in t, 'ux-escape-closes-card-before-folders')
        checks += s.checks

    with OpdsFixture() as server:
        state = evidence / 'ux-state'
        with Session(args, evidence, 'ux-library-and-catalogues', plain, columns=80, rows=32,
                     theme='light', state=state) as s:
            s.wait(lambda t: 'TEXT START' in t, 'ux-library-reading')
            menuAction(s, 'Library', 'ux-menu-library')
            s.wait(lambda t: '0 books | 0 folders | Ready' in t, 'ux-library-empty')
            require('Folder ' not in s.text(),
                    'Library starts with folder administration exposed')
            clickCaption(s, 'Folders')
            s.wait(lambda t: 'Folder ' in t, 'ux-folders-open')
            clickCaption(s, 'Folders')
            s.wait(lambda t: 'Folder ' not in t, 'ux-folders-close')
            s.send(b'\x1bo')
            s.wait(lambda t: 'No catalogues yet' in t and 'New' in t, 'ux-catalogues-empty')
            require('Save' not in s.text() and 'Cancel edit' not in s.text(), 'Empty manager exposes form before New')
            clickCaption(s, 'New')
            s.wait(lambda t: 'Cancel edit' in t and 'Save' in t, 'ux-new-catalogue-form')
            editField(s, 'Name', 'Cancelled catalogue')
            editField(s, 'URL', server.url + '/root')
            clickCaption(s, 'Cancel edit')
            s.wait(lambda t: 'Cancel edit' not in t and 'No catalogues yet' in t, 'ux-cancel-new')
            require(catalogueRows(state) == [], 'Cancel edit persisted a new catalogue')
            clickCaption(s, 'New')
            s.wait(lambda t: 'Cancel edit' in t, 'ux-new-again')
            editField(s, 'Name', 'Saved UX catalogue')
            editField(s, 'URL', 'not-an-opds-url')
            s.send(b'\r')
            s.idle()
            require('Cancel edit' in s.text() and 'Saved UX catalogue' in s.text(),
                    'Invalid save closed the form or discarded its draft')
            require(catalogueRows(state) == [], 'Invalid catalogue save created a row')
            editField(s, 'URL', server.url + '/root', 'not-an-opds-url')
            s.send(b'\r')
            s.wait(lambda t: 'Saved UX catalogue | ' + server.url + '/root' in t and 'Cancel edit' not in t,
                   'ux-save-closes-form')
            clickCaption(s, 'Edit')
            s.wait(lambda t: 'Cancel edit' in t, 'ux-edit-catalogue')
            editField(s, 'Name', 'Uncommitted rename', 'Saved UX catalogue')
            s.send(b'\x1b')
            s.wait(lambda t: 'Cancel edit' not in t and 'Saved UX catalogue | ' in t, 'ux-escape-discards-edit')
            require(catalogueRows(state)[0][2] == 'Saved UX catalogue', 'Escape changed a saved catalogue')
            clickCaption(s, 'New')
            s.wait(lambda t: 'Cancel edit' in t, 'ux-deferred-save-new')
            editField(s, 'Name', 'Deferred UX catalogue')
            editField(s, 'URL', server.url + '/listing')
            # Hold only the synthetic database. Observe busy DATA without the
            # normal settle delay, which would exceed SQLite's200ms busy bound.
            with sqlite3.connect(state / 'library.sqlite') as blocking:
                blocking.execute('BEGIN IMMEDIATE')
                try:
                    s.send(b'\r')
                    s.child.wait(lambda t: 'Loading' in t, 'accepted catalogue save is busy')
                    s.send(b'\x1bOP')
                finally:
                    blocking.rollback()
            s.wait(lambda t: 'TEXT START' in t and any(row[2] == 'Deferred UX catalogue' for row in catalogueRows(state)),
                   'ux-save-completes-after-reading-return')
            s.send(b'\x1b[B')
            s.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0), 'ux-save-completion-keeps-reading-focus')
            current_title, current_url = 'Saved UX catalogue', server.url + '/root'
            target_id = next(row[0] for row in catalogueRows(state) if row[2] == current_title)
            for field, accepted, draft in [('Name', 'Accepted name snapshot', 'Uncommitted name draft'),
                                           ('URL', server.url + '/before-url-edit', server.url + '/after-url-edit')]:
                s.send(b'\x1bo')
                s.wait(lambda t: current_title + ' | ' + current_url in t and 'New' in t,
                       'ux-pending-' + field.lower() + '-manager')
                clickCaption(s, current_title + ' | ' + current_url)
                clickCaption(s, 'Edit')
                s.wait(lambda t: 'Cancel edit' in t, 'ux-pending-' + field.lower() + '-editor')
                editField(s, field, accepted, current_title if field == 'Name' else current_url)
                screen_rows = s.text().splitlines()
                field_row = next(i for i, value in enumerate(screen_rows) if value.startswith(field + ' '))
                field_column = screen_rows[field_row].index(field) + len(field) + 3
                save_row = next(i for i, value in enumerate(screen_rows) if '[ Save ]' in value)
                save_column = screen_rows[save_row].index('[ Save ]') + 4
                save_click = f'\x1b[<0;{save_column + 1};{save_row + 1}M\x1b[<0;{save_column + 1};{save_row + 1}m'.encode()
                draft_input = (f'\x1b[<0;{field_column + 1};{field_row + 1}M\x1b[<0;{field_column + 1};{field_row + 1}m'.encode()
                               + b'\x01' + b'\x1b[3~' * len(accepted) + draft.encode('utf-8'))
                accepted_title = accepted if field == 'Name' else current_title
                accepted_url = accepted if field == 'URL' else current_url
                with sqlite3.connect(state / 'library.sqlite') as blocking:
                    blocking.execute('BEGIN IMMEDIATE')
                    try:
                        s.send(save_click)
                        s.child.wait(lambda t: 'Loading' in t, 'accepted ' + field + ' save is busy')
                        s.send(draft_input)
                        s.child.wait(lambda t: draft in t and 'Cancel edit' in t,
                                     'new ' + field + ' draft rendered before save completion')
                    finally:
                        blocking.rollback()
                s.wait(lambda t: 'Cancel edit' in t and draft in t and
                       (target_id, accepted_url, accepted_title) in catalogueRows(state),
                       'ux-pending-' + field.lower() + '-preserves-new-draft')
                clickCaption(s, 'Save')
                current_title = draft if field == 'Name' else current_title
                current_url = draft if field == 'URL' else current_url
                s.wait(lambda t: 'Cancel edit' not in t and current_title + ' | ' + current_url in t and
                       (target_id, current_url, current_title) in catalogueRows(state),
                       'ux-pending-' + field.lower() + '-explicit-save')
            with server.lock:
                require(not server.requests, 'Offline catalogue editing contacted a server')
            checks += s.checks
    return checks


def settings(args, evidence, plain):
    """Check discoverable settings and native preview transactions through user input."""
    from native_smoke import require, reading_mark
    import xml.etree.ElementTree as ET

    checks = []
    for columns, mode in [(48, 'dark'), (144, 'light')]:
        state = evidence / f'settings-state-{columns}'
        state.mkdir()
        preferences = state / 'preferences.xml'
        changed = 'light' if mode == 'dark' else 'dark'

        def saved_theme():
            if not preferences.exists():
                return None
            return ET.parse(preferences).getroot().get('theme')

        def settings_visible(text):
            return 'Appearance...' in text and 'Theme: ' in text

        def appearance_visible(text):
            return 'Appearance' in text and '[ Apply ]' in text and '[ Cancel ]' in text

        with Session(args, evidence, f'settings-{columns}', plain, columns=columns, rows=20 if columns == 48 else 32,
                     theme=mode, state=state, extra_args=['--text-mode', 'reflow']) as session:
            session.wait(lambda t: 'TEXT START' in t and reading_mark(t) == (1, 0), 'settings-reading')
            def check_dialog_colors(expected_mode, label, anchor='Preview dialog colors.'):
                screen = session.capture(label)
                colors = ('#4c4f69', '#eff1f5') if expected_mode == 'light' else ('#d8dee9', '#2e3440')
                row = next(y for y, cells in enumerate(screen.grid) if anchor in ''.join(cells))
                column = ''.join(screen.grid[row]).index(anchor)
                require(screen.colors[row][column][:2] == colors, 'Unexpected dialog palette: ' + label)

            original = reading_mark(session.text())
            original_preferences = preferences.read_bytes() if preferences.exists() else None
            require('[ Menu (F2) ]' in session.text(), 'Menu omitted its keyboard discovery hint')
            session.send(b'\x1bOQ')
            session.wait(lambda t: 'Menu / Tab focus' in t and 'Settings' in t, 'settings-menu-keyboard')
            session.send(b'\x1b[B\r')
            session.wait(settings_visible, 'settings-keyboard-open')
            require('Theme: ' + mode in session.text(), 'Settings does not describe the committed theme')
            require('Keymap: standard' in session.text(), 'Settings omits the current keymap')
            clickCaption(session, '[ Vim ]')
            session.wait(lambda t: 'Keymap: vim' in t and (state / 'keymap-selection.xml').exists(),
                         'settings-keymap-vim')
            require(ET.parse(state / 'keymap-selection.xml').getroot().get('profile') == 'vim',
                    'Vim selection was not persisted')
            clickCaption(session, '[ Emacs ]')
            session.wait(lambda t: 'Keymap: emacs' in t and
                         ET.parse(state / 'keymap-selection.xml').getroot().get('profile') == 'emacs',
                         'settings-keymap-emacs')
            clickCaption(session, '[ Standard ]')
            session.wait(lambda t: 'Keymap: standard' in t and
                         ET.parse(state / 'keymap-selection.xml').getroot().get('profile') == 'standard',
                         'settings-keymap-standard')
            clickCaption(session, '[ Vim ]')
            session.wait(lambda t: 'Keymap: vim' in t and
                         ET.parse(state / 'keymap-selection.xml').getroot().get('profile') == 'vim',
                         'settings-keymap-final-vim')
            session.send(b'\x1bOS\x1b[20~\x1bOP\x1b[6~')
            session.idle()
            session.capture('settings-page-input-stays-modal')
            require('Settings' in session.text() and '[ Close ]' in session.text(),
                    'Reader navigation escaped the settings modal')
            # PageDown legitimately scrolls the narrow dialog's content. Return
            # to its top before activating the appearance control.
            session.send(b'\x1b[5~')
            session.wait(settings_visible, 'settings-scroll-return')
            clickCaption(session, '[ Appearance... ]')
            waitSettled(session, appearance_visible, 'settings-appearance')
            clickAppearanceChoice(session, 'Light' if changed == 'light' else 'Dark', mode)
            waitPreviewPalette(session, changed, 'settings-preview')
            check_dialog_colors(changed, 'settings-preview-colors')
            require((preferences.read_bytes() if preferences.exists() else None) == original_preferences,
                    'Preview persisted the uncommitted theme')
            clickCaption(session, '[ Cancel ]')
            session.wait(lambda t: settings_visible(t) and 'Theme: ' + mode in t, 'settings-preview-cancel')
            require((preferences.read_bytes() if preferences.exists() else None) == original_preferences,
                    'Cancel persisted a draft theme')
            session.send(b'\x1b')
            session.wait(lambda t: not settings_visible(t) and 'Menu / Tab focus' in t, 'settings-close-restores-menu')
            session.send(b'\x1b')
            session.wait(lambda t: 'Menu / Tab focus' not in t and 'TEXT START' in t,
                         'settings-close-restores-book')
            # Keymap selection reports feedback in the progress line until Esc.
            session.send(b'\x1b')
            session.wait(lambda t: reading_mark(t) == original, 'settings-cancel-preserves-book')

            menuAction(session, 'Settings', 'settings-mouse-menu')
            session.wait(settings_visible, 'settings-mouse-open')
            clickCaption(session, '[ Appearance... ]')
            waitSettled(session, appearance_visible, 'settings-appearance-apply')
            clickAppearanceChoice(session, 'Light' if changed == 'light' else 'Dark', mode)
            waitPreviewPalette(session, changed, 'settings-preview-apply')
            check_dialog_colors(changed, 'settings-preview-apply-colors')
            clickCaption(session, '[ Apply ]')
            session.wait(lambda t: settings_visible(t) and 'Theme: ' + changed in t and saved_theme() == changed,
                         'settings-apply-persists')
            session.send(b'\x1b')
            session.wait(lambda t: not settings_visible(t), 'settings-close-after-apply')
            session.send(b'\x1b')
            session.wait(lambda t: 'Menu / Tab focus' not in t and 'TEXT START' in t,
                         'settings-apply-returns-book')
            screen = session.capture('settings-book-theme-applied')
            row = next(y for y, cells in enumerate(screen.grid) if 'TEXT START' in ''.join(cells))
            column = ''.join(screen.grid[row]).index('TEXT START')
            expected_colors = ('#4c4f69', '#eff1f5') if changed == 'light' else ('#d8dee9', '#2e3440')
            require(screen.colors[row][column][:2] == expected_colors,
                    'Appearance Apply did not update the book colors')
            # A theme notification temporarily replaces the progress status.
            session.send(b'\x1b')
            session.wait(lambda t: reading_mark(t) == original, 'settings-apply-preserves-book')

            menuAction(session, 'Settings', 'settings-resize-menu')
            session.wait(settings_visible, 'settings-before-resize')
            clickCaption(session, '[ Appearance... ]')
            waitSettled(session, appearance_visible, 'settings-appearance-before-resize')
            clickAppearanceChoice(session, 'Dark' if changed == 'light' else 'Light', changed)
            waitPreviewPalette(session, mode, 'settings-resize-draft')
            check_dialog_colors(mode, 'settings-resize-draft-colors')
            # Queue successive geometry changes without waiting for a recreated
            # scene's first layout, retaining the pending modal across restarts.
            session.resize(80 if columns == 48 else 100, 24)
            session.resize(100 if columns == 48 else 80, 22)
            session.resize(80 if columns == 48 else 100, 20 if columns == 48 else 32)
            session.wait(appearance_visible, 'settings-resize-restores-appearance')
            check_dialog_colors(changed, 'settings-resize-discards-preview-colors')
            session.send(b'\x1b')
            session.wait(lambda t: settings_visible(t) and 'Theme: ' + changed in t,
                         'settings-resize-cancel-keeps-committed')
            require(saved_theme() == changed, 'Resize saved the discarded preview')

            if columns == 144:
                clickCaption(session, '[ Appearance... ]')
                waitSettled(session, appearance_visible, 'settings-recovery-open')
                clickAppearanceChoice(session, 'Dark' if changed == 'light' else 'Light', changed)
                waitPreviewPalette(session, mode, 'settings-recovery-preview')
                check_dialog_colors(mode, 'settings-recovery-preview-colors')
                clickCaption(session, 'Close (keep preview)')
                session.wait(settings_visible, 'settings-recovery-close')
                clickCaption(session, '[ Appearance... ]')
                waitSettled(session, appearance_visible, 'settings-recovery-reopen')
                session.send(b'\x1b')
                session.wait(lambda t: settings_visible(t) and 'Theme: ' + changed in t,
                             'settings-recovery-cancel-no-stranded-preview')
                require(saved_theme() == changed, 'Recovery close changed the persisted theme')

            session.send(b'\x1b')
            session.wait(lambda t: not settings_visible(t), 'settings-final-close')
            session.send(b'\x1b')
            session.wait(lambda t: 'Menu / Tab focus' not in t and reading_mark(t) == original,
                         'settings-final-reading')
            session.send(b'\x1b[B')
            session.wait(lambda t: (reading_mark(t) or (0, 0)) > original,
                         'settings-return-restores-reading-focus')
            checks += session.checks

        with Session(args, evidence, f'settings-keymap-restart-{columns}', plain, columns=columns,
                     rows=20 if columns == 48 else 32, theme=mode, state=state) as session:
            session.wait(lambda t: 'TEXT START' in t, 'settings-keymap-restart-reading')
            menuAction(session, 'Settings', 'settings-keymap-restart-menu')
            session.wait(lambda t: settings_visible(t) and 'Keymap: vim' in t,
                         'settings-keymap-restart-restored')
            checks += session.checks
        # Preview/cancel and commit each additional palette in both widths.
        for extra in ('paper', 'midnight'):
            # Palette persistence must not inherit the earlier navigation case's
            # saved reading position or its different literal/reflow block IDs.
            state = evidence / f'settings-extra-state-{columns}-{extra}'
            state.mkdir()
            preferences = state / 'preferences.xml'
            with Session(args, evidence, f'settings-{columns}-{extra}', plain, columns=columns,
                         rows=20 if columns == 48 else 32, theme=mode, state=state,
                         extra_args=['--text-mode', 'reflow']) as session:
                session.wait(lambda t: 'TEXT START' in t, 'extra-theme-reading')
                menuAction(session, 'Settings', 'extra-theme-menu')
                session.wait(settings_visible, 'extra-theme-settings')
                clickCaption(session, '[ Appearance... ]')
                session.wait(appearance_visible, 'extra-theme-dialog')
                clickCaption(session, 'Paper' if extra == 'paper' else 'Midnight')
                session.wait(lambda t: 'Preview dialog colors.' in t, 'extra-theme-preview')
                colors = ('#48392d', '#faf4e3') if extra == 'paper' else ('#dde2e5', '#101319')
                screen = session.capture('extra-theme-preview-colors')
                row = next(y for y, cells in enumerate(screen.grid) if 'Preview dialog colors.' in ''.join(cells))
                column = ''.join(screen.grid[row]).index('Preview dialog colors.')
                require(screen.colors[row][column][:2] == colors, 'Extra theme preview has wrong palette')
                old = saved_theme()
                session.resize(80 if columns == 48 else 100, 24 if columns == 48 else 32)
                session.wait(appearance_visible, 'extra-theme-resize-restores-dialog')
                screen = session.capture('extra-theme-resize-discarded-preview')
                row = next(y for y, cells in enumerate(screen.grid) if 'Preview dialog colors.' in ''.join(cells))
                column = ''.join(screen.grid[row]).index('Preview dialog colors.')
                committed = ('#d8dee9', '#2e3440') if mode == 'dark' else ('#4c4f69', '#eff1f5')
                require(screen.colors[row][column][:2] == committed, 'Resize retained the uncommitted preview')
                clickCaption(session, 'Paper' if extra == 'paper' else 'Midnight')
                session.wait(lambda t: 'Preview dialog colors.' in t, 'extra-theme-preview-after-resize')
                clickCaption(session, '[ Cancel ]')
                session.wait(settings_visible, 'extra-theme-cancel')
                require(saved_theme() == old, 'Preview cancel changed the persisted theme')
                clickCaption(session, '[ Appearance... ]')
                session.wait(appearance_visible, 'extra-theme-dialog-apply')
                clickCaption(session, 'Paper' if extra == 'paper' else 'Midnight')
                session.wait(lambda t: 'Preview dialog colors.' in t, 'extra-theme-preview-apply')
                clickCaption(session, '[ Apply ]')
                session.wait(lambda t: settings_visible(t) and 'Theme: ' + extra in t and saved_theme() == extra,
                             'extra-theme-apply')
                checks += session.checks

            with Session(args, evidence, f'settings-{columns}-{extra}-restart', plain, columns=columns,
                         rows=20 if columns == 48 else 32, state=state,
                         extra_args=['--text-mode', 'reflow']) as session:
                session.wait(lambda t: 'TEXT START' in t, 'extra-theme-restart-reading')
                screen = session.capture('extra-theme-restart-colors')
                row = next(y for y, cells in enumerate(screen.grid) if 'TEXT START' in ''.join(cells))
                column = ''.join(screen.grid[row]).index('TEXT START')
                require(screen.colors[row][column][:2] == colors, 'Saved extra theme was not restored')
                checks += session.checks
    return checks


def chooser(args, evidence, plain):
    """Exercise complete browsing and navigation with original large-folder fixtures."""
    from native_smoke import require, reading_mark
    from unittest.mock import patch

    home = evidence / 'chooser-home'
    home.mkdir()
    (home / 'HOME-FIXTURE.fb2').write_bytes(book_bytes())
    folder = evidence / 'chooser-fixtures'
    folder.mkdir()
    for index in range(2500):
        (folder / f'folder-{index:05d}').mkdir()
    # Exceed the legacy visit limit with a large unfiltered directory.
    for index in range(17000):
        (folder / f'noise-{index:05d}.bin').write_bytes(b'')
    target = folder / 'Пушкин — полное имя.fb2'
    target.write_bytes(book_bytes().replace(b'OPDS ORIGINAL READING BODY', b'CHOOSER TARGET BOOK'))
    source = folder / 'Makefile'
    source.write_text('all:\n\t@echo CHOOSER_SOURCE_MARKER\n', encoding='utf-8')
    before = hashlib.sha256(target.read_bytes()).hexdigest()
    checks = []

    def field(session, label, value, commit=True):
        rows = session.text().splitlines()
        row = next(y for y, text in enumerate(rows) if re.search(r'(?:^|[│ ])' + label + r'\s', text))
        # SDK chooser labels occupy six cells followed by a one-cell gap.
        field_label_columns = 6
        column = rows[row].index(label) + field_label_columns + 1
        session.send(f'\x1b[<0;{column + 1};{row + 1}M\x1b[<0;{column + 1};{row + 1}m'.encode())
        session.idle()
        session.send(b'\x01' + b'\x1b[3~' * 512 + value.encode('utf-8') + (b'\r' if commit else b''))

    def path_shows(text, name):
        return any('Path' in row and name in row for row in text.splitlines())

    def selected_row(session, name, mode, label):
        screen = session.capture(label)
        row = next(y for y, cells in enumerate(screen.grid) if name in ''.join(cells) and 'Path' not in ''.join(cells))
        column = ''.join(screen.grid[row]).index(name)
        expected = ('#2e3440', '#88c0d0') if mode == 'dark' else ('#eff1f5', '#1e6699')
        require(screen.colors[row][column][:2] == expected, 'Returning navigation lost its selected row')

    for columns, rows, mode in [(144, 36, 'dark'), (48, 18, 'light'),
                                (48, 18, 'dark'), (144, 36, 'light')]:
        with patch.dict(os.environ, {'USERPROFILE' if os.name == 'nt' else 'HOME': str(home.resolve())}), \
             Session(args, evidence, f'chooser-{mode}-{columns}', plain, columns=columns, rows=rows,
                     theme=mode, extra_args=['--text-mode', 'reflow']) as session:
            session.wait(lambda t: 'TEXT START' in t and reading_mark(t) == (1, 0), 'chooser-reading')
            original = reading_mark(session.text())
            openFileDialog(session, 'chooser-open')
            replaceDialogPath(session, folder.resolve())
            session.send(b'\r')
            session.wait(lambda t: 'folder-00000' in t and 'Page 1' in t, 'chooser-large-first-page')
            require('truncated' not in session.text().lower(), 'Large directory still loses entries')
            for caption in ['Path', 'Find']:
                require(caption in session.text(), 'Chooser field clipped at ' + str(columns) + ': ' + caption)
            for caption in ['Back', 'Up', 'Drives' if os.name == 'nt' else 'Root', 'Home', 'Clear',
                            'First', 'Previous', 'Next', 'Open', 'Cancel']:
                require(re.search(r'\[ *' + re.escape(caption) + r' *\]', session.text()) is not None,
                        'Chooser button contour or caption clipped at ' + str(columns) + ': ' + caption)
            clickDialogControl(session, 'Next', line_contains='First')
            session.wait(lambda t: 'folder-02048' in t and 'Page 2' in t, 'chooser-large-next-page')
            clickCaption(session, 'folder-02048')
            session.send(b'\r')
            session.wait(lambda t: '0 items' in t and 'folder-02049' not in t,
                         'chooser-enter-child')
            session.send(b'\x1b[1;3A')
            session.wait(lambda t: 'folder-02048' in t and 'Page 2' in t and not path_shows(t, 'folder-02048'),
                         'chooser-alt-up-restores-page')
            selected_row(session, 'folder-02048', mode, 'chooser-up-restores-selection')
            session.send(b'\r')
            session.wait(lambda t: '0 items' in t, 'chooser-enter-after-up')
            session.send(b'\x1b[1;3D')
            session.wait(lambda t: 'folder-02048' in t and 'Page 2' in t and not path_shows(t, 'folder-02048'),
                         'chooser-alt-back-restores-page')
            selected_row(session, 'folder-02048', mode, 'chooser-back-restores-selection')
            clickCaption(session, 'folder-02049')
            other_columns, other_rows = (48, 18) if columns == 144 else (144, 36)
            session.resize(other_columns, other_rows)
            session.wait(lambda t: 'Page 2' in t and 'folder-02049' in t,
                         'chooser-resize-restores-page')
            selected_row(session, 'folder-02049', mode, 'chooser-resize-restores-native-selection')
            session.resize(columns, rows)
            session.wait(lambda t: 'Page 2' in t and 'folder-02049' in t,
                         'chooser-resize-back-restores-page')
            selected_row(session, 'folder-02049', mode, 'chooser-resize-back-restores-selection')
            clickDialogControl(session, 'First', line_contains='Next')
            session.wait(lambda t: 'Page 1' in t and 'folder-00000' in t, 'chooser-first-from-later-page')
            field(session, 'Find', 'folder-')
            session.wait(lambda t: re.search(r'Find\s+folder-', t) and 'Page 1' in t and 'folder-00000' in t,
                         'chooser-applied-query')
            clickDialogControl(session, 'Next', line_contains='First')
            session.wait(lambda t: 'Page 2' in t and '/ 452' in t and 'folder-02048' in t, 'chooser-query-next-page')
            draft = 'UNSUBMITTED native path'
            field(session, 'Path', draft, commit=False)
            session.wait(lambda t: draft in t and 'Page 2' in t,
                         'chooser-unsubmitted-draft-ready-before-resize')
            session.resize(other_columns, other_rows)
            session.wait(lambda t: draft in t and 'folder-' in t and 'Page 2' in t,
                         'chooser-resize-preserves-draft-and-applied-query')
            session.send(b'\x1b[F' + b'x')
            session.wait(lambda t: draft + 'x' in t, 'chooser-resize-preserves-editor-focus')
            session.resize(100, 24)
            session.resize(columns, rows)
            session.wait(lambda t: draft + 'x' in t and 'folder-' in t and 'Page 2' in t,
                         'chooser-rapid-resize-retains-pending-context')
            session.send(b'\x1b')
            session.wait(lambda t: '[ Open book ]' not in t and reading_mark(t) == original,
                         'chooser-resize-cancel-keeps-book')
            openFileDialog(session, 'chooser-open-after-resize-cancel')
            replaceDialogPath(session, folder.resolve())
            session.send(b'\r')
            session.wait(lambda t: 'folder-00000' in t and 'Page 1' in t,
                         'chooser-after-cancel-clean-query')
            clickDialogControl(session, 'First', line_contains='Next')
            session.wait(lambda t: 'folder-00000' in t and 'Page 1' in t, 'chooser-first-page')
            field(session, 'Find', 'noise-16999.bin')
            session.wait(lambda t: 'noise-16999.bin' in t, 'chooser-all-files-finds-native-tail')
            field(session, 'Find', 'пУШКИН')
            session.wait(lambda t: target.name in t and 'folder-00000' not in t,
                         'chooser-unicode-filter-scans-whole-folder')
            session.send(b'\x1b')
            session.wait(lambda t: '[ Open book ]' not in t and reading_mark(t) == original,
                         'chooser-cancel-preserves-reading')
            session.send(b'\x1b[B')
            session.wait(lambda t: (reading_mark(t) or (0, 0)) > original,
                         'chooser-cancel-restores-focus')
            openFileDialog(session, 'chooser-reopen')
            clickDialogControl(session, 'Home')
            session.wait(lambda t: 'HOME-FIXTURE.fb2' in t, 'chooser-explicit-home')
            field(session, 'Path', str(folder.resolve()))
            session.wait(lambda t: 'folder-00000' in t and 'Page 1' in t, 'chooser-reopen-resets-filter')
            field(session, 'Find', 'пушкин')
            session.wait(lambda t: target.name in t and 'folder-00000' not in t, 'chooser-target-found')
            clickCaption(session, target.name)
            session.send(b'\r')
            session.wait(lambda t: 'CHOOSER TARGET BOOK' in t and '[ Open book ]' not in t,
                         'chooser-opens-filtered-native-path')
            openFileDialog(session, 'chooser-open-source')
            replaceDialogPath(session, folder.resolve())
            session.send(b'\r')
            session.wait(lambda t: '[ Open book ]' in t and 'folder-00000' in t, 'chooser-source-folder')
            field(session, 'Find', 'Makefile')
            session.wait(lambda t: any('Makefile' in row and 'Find' not in row and 'Path' not in row
                                       for row in t.splitlines()), 'chooser-finds-extensionless-source')
            rows = session.text().splitlines()
            row = next(i for i, text in enumerate(rows) if 'Makefile' in text and 'Find' not in text and 'Path' not in text)
            column = rows[row].index('Makefile') + len('Makefile') // 2
            session.send(f'\x1b[<0;{column + 1};{row + 1}M\x1b[<0;{column + 1};{row + 1}m'.encode())
            session.idle()
            session.send(b'\r')
            session.wait(lambda t: 'CHOOSER_SOURCE_MARKER' in t and '[ Open book ]' not in t,
                         'chooser-opens-extensionless-source')
            require(hashlib.sha256(target.read_bytes()).hexdigest() == before, 'Chooser modified a book fixture')
            checks += session.checks
    return checks


def source(args, evidence):
    """Qualify bounded source colors, chooser/recent and original-byte positions."""
    from native_smoke import require
    import xml.etree.ElementTree as ET

    folder = evidence / 'source-files'
    folder.mkdir()
    cpp = folder / 'пример.CPP'
    cpp.write_text('// SOURCE START\n' + ''.join(f'int value_{i:03d} = 42;\n' for i in range(100)), encoding='utf-8')
    data = folder / 'source.json'
    data.write_text('{"name": "SOURCE JSON", "enabled": true, "count": 42}\n', encoding='utf-8')
    originals = {path: hashlib.sha256(path.read_bytes()).hexdigest() for path in (cpp, data)}
    checks = []

    def source_byte(text):
        match = re.search(r'Source\s*\|\s*byte\s+(\d+)\s*/', text)
        return int(match.group(1)) if match else None

    for mode in ('dark', 'light'):
        state = evidence / ('source-state-' + mode)
        state.mkdir()
        with Session(args, evidence, 'source-' + mode, cpp, state=state, theme=mode,
                     extra_args=['--encoding', 'utf-8']) as session:
            session.wait(lambda t: 'SOURCE START' in t and 'value_000' in t, 'source-literal-reading')
            screen = session.capture('source-keyword-colors')
            row = next(y for y, cells in enumerate(screen.grid) if 'int value_000' in ''.join(cells))
            column = ''.join(screen.grid[row]).index('int value_000')
            require(screen.colors[row][column][0] != screen.colors[row][column + 4][0],
                    'Standalone C++ keyword did not retain syntax coloring')
            session.send(b'\x1b[6~')
            session.wait(lambda t: (source_byte(t) or 0) > 0, 'source-page-navigation')
            saved = source_byte(session.text())
            openBook(session, data.resolve(), 'source-chooser-json')
            session.wait(lambda t: 'SOURCE JSON' in t and '[ Open book ]' not in t, 'source-json-opened')
            screen = session.capture('source-json-colors')
            row = next(y for y, cells in enumerate(screen.grid) if '"enabled": true' in ''.join(cells))
            line = ''.join(screen.grid[row])
            require(screen.colors[row][line.index('true')] != screen.colors[row][line.index('SOURCE JSON')],
                    'JSON shared lexer roles did not reach the native viewport')
            menuAction(session, 'Text encoding', 'source-encoding-menu')
            session.wait(lambda t: 'Text encoding' in t and 'UTF-8' in t, 'source-encoding-chooser')
            session.send(b'\x1b')
            session.wait(lambda t: 'SOURCE JSON' in t and 'Suggested first; Tab for full list.' not in t,
                         'source-encoding-cancel-keeps-source')
            checks += session.checks

        positions = list(state.glob('bounded-v1-*/*.xml'))
        require(len(positions) == 2, 'Source files must save in their own encoding-specific profile')
        require(all(ET.parse(path).getroot().get('version') == '4' and
                    ET.parse(path).getroot().get('source_byte') is not None for path in positions),
                'Bounded source must persist original-byte positions in schema version 4')
        recent = state / 'recent.xml'
        require(recent.exists() and cpp.resolve().as_posix() in recent.read_text(encoding='utf-8'),
                'Source file did not survive recent-file persistence')
        with Session(args, evidence, 'source-restore-' + mode, cpp, state=state, theme=mode,
                     extra_args=['--encoding', 'utf-8']) as session:
            session.wait(lambda t: source_byte(t) == saved, 'source-position-restored')
            checks += session.checks

    require(all(hashlib.sha256(path.read_bytes()).hexdigest() == digest for path, digest in originals.items()),
            'Source viewing modified an original fixture')
    return checks


def book_bytes():
    return (b'<?xml version="1.0" encoding="UTF-8"?>'
            b'<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">'
            b'<description><title-info><book-title>Embedded Other Title</book-title>'
            b'<lang>en</lang></title-info></description>'
            b'<body><section><p>OPDS ORIGINAL READING BODY</p></section></body></FictionBook>')

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built native Reader executable.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New directory for fixtures and VT/text/color/JSON results; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Windows only: existing ConPTY runtime; omitted uses system runtime.')
    parser.add_argument('--scenario', choices=['commands', 'contents', 'themes', 'keymaps', 'library', 'opds', 'details', 'ux', 'settings', 'chooser', 'source', 'all'], default='all', help='Interaction group to check; default all.')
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
        if args.scenario in ('themes', 'all'):
            checks += themes(args, evidence, plain)
        if args.scenario in ('keymaps', 'all'):
            checks += keymaps(args, evidence, plain, toc)
        if args.scenario in ('library', 'all'):
            checks += library(args, evidence, plain)
        if args.scenario in ('opds', 'all'):
            checks += opds(args, evidence, plain)
        if args.scenario in ('details', 'all'):
            checks += details(args, evidence, plain)
        if args.scenario in ('ux', 'all'):
            checks += ux(args, evidence, plain, toc)
        if args.scenario in ('settings', 'all'):
            checks += settings(args, evidence, plain)
        if args.scenario in ('chooser', 'all'):
            checks += chooser(args, evidence, plain)
        if args.scenario in ('source', 'all'):
            checks += source(args, evidence)
        (evidence / 'summary.json').write_text(json.dumps({'passed': True, 'checks': checks, 'physical_pixels_verified': False, 'host_capabilities': synthetic_graphics_profile()}, indent=2) + '\n')
        print(f'Passed {len(checks)} Reader UI observations.')
    except Exception as error:
        print(f'{type(error).__name__}: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
