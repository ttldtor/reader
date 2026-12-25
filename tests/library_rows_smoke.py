# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check two-line library rows through real Reader input/output.

python tests/library_rows_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY
Creates 138 original local books (137 FB2 plus an EPUB alternative), a mixed
loopback OPDS page and isolated states. Verifies row metadata, selection, paging,
mouse activation on either line, wheel movement and resize in dark/light at 48/112
columns. Never reads user books/state or contacts public services; owns/closes its
hidden Reader children and server. Writes raw VT, input traces, color/text/JSON
frames and summary.json. Frames are reconstructed cells, not physical screenshots.
--scope selects local/opds/all(default); --theme dark/light/all(default);
--columns 48/112 limits the default two-width matrix; --rows defaults to 28 (minimum 20).
--conpty-dll selects an existing modern Windows runtime; otherwise system runtime.
Exit 0 pass/help, 1 assertion/runtime/I/O error, 2 invalid arguments. --help needs no
working inputs, creates no fixtures and does not launch Reader. No builds occur.
"""
from __future__ import annotations
import argparse
import http.server
import json
import re
import sys
import threading
import traceback
import zipfile
from pathlib import Path
sys.dont_write_bytecode = True
from native_smoke import require
from reader_ui_smoke import Session, waitSettled, clickCaption
DOWN, F1 = (b'\x1b[B', b'\x1bOP')
PAGE_DOWN, PAGE_UP, HOME, END = (b'\x1b[6~', b'\x1b[5~', b'\x1b[H', b'\x1b[F')
LOCAL_COUNT = 138

def fb2(index):
    title = f'Shelf Book {index:03d}'
    if index == 5:
        title += ' — 東京 café é extra long title for measured clipping'
    author = f'Writer {index:03d}' + (' with a deliberately long author name 東京' if index == 0 else '')
    return f'<?xml version="1.0" encoding="UTF-8"?><FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0"><description><title-info><author><last-name>{author}</last-name></author><book-title>{title}</book-title><lang>en</lang></title-info></description><body><section><p>ROW OPEN {index:03d} FB2</p></section></body></FictionBook>'.encode()

def fixtures(out):
    books = out / 'books'
    books.mkdir()
    for index in range(137):
        (books / f'{index:03d}.fb2').write_bytes(fb2(index))
    with zipfile.ZipFile(books / '000.epub', 'w') as z:
        z.writestr('mimetype', 'application/epub+zip')
        z.writestr('META-INF/container.xml', '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="content.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
        z.writestr('content.opf', '<package xmlns="http://www.idpf.org/2007/opf" unique-identifier="book" version="2.0"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:identifier id="book">urn:shelf-000-epub</dc:identifier><dc:title>Shelf Book 000</dc:title><dc:creator>Writer 000 with a deliberately long author name 東京</dc:creator><dc:language>en</dc:language></metadata><manifest><item id="text" href="text.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="text"/></spine></package>')
        z.writestr('text.xhtml', '<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Shelf Book 000</title></head><body><p>ROW OPEN 000 EPUB</p></body></html>')
    return books

def position(s):
    match = re.search('(?:Library|OPDS) (\\d+)/(\\d+)', s.text())
    return tuple(map(int, match.groups())) if match else (0, 0)

def click_cell(s, x, y, button=0):
    s.send(f'\x1b[<{button};{x + 1};{y + 1}M\x1b[<{button};{x + 1};{y + 1}m'.encode())

def rows(s, pattern):
    screen = s.observe()
    result = []
    for y, cells in enumerate(screen.grid):
        match = re.search(pattern, ''.join(cells))
        if match:
            result.append((y, match))
    return (screen, result)

def check_rows(s, label):
    screen, entries = rows(s, 'Shelf Book (\\d{3})')
    require(len(entries) >= 2, 'Too few visible publication rows')
    for y, match in entries:
        title = ''.join(screen.grid[y])
        details = ''.join(screen.grid[y + 1])
        require('Writer' not in title, 'Author remains attached to title')
        require('Writer ' + match[1] in details, 'Author not on the second line')
        require('FB2' in details or 'EPUB' in details, 'Format was clipped from metadata line')
    first = entries[:2]
    if first[0][1][1] == '000' and first[1][1][1] == '000':
        require({re.search('(EPUB|FB2)', ''.join(screen.grid[y + 1]))[1] for y, _ in first} == {'FB2', 'EPUB'}, 'Alternative formats not distinguishable')
    selected = next((y for y, _ in entries if ''.join(screen.grid[y]).lstrip('│ ').startswith('>')), None)
    require(selected is not None, 'Selected publication not visible')
    x = next((i for i, c in enumerate(screen.grid[selected]) if c == '>'))
    require(screen.colors[selected][x][1] == screen.colors[selected + 1][x][1], 'Selection background does not span both lines')
    other = next((y for y, _ in entries if y != selected))
    require(screen.colors[selected][x][1] != screen.colors[other][x][1], 'Selection is not visually distinct')
    if screen.columns == 48:
        for y, match in entries:
            if match[1] == '005':
                require('…' in ''.join(screen.grid[y]), 'Long title lacks an ellipsis')
            if match[1] == '000':
                require('…' in ''.join(screen.grid[y + 1]), 'Long author lacks an ellipsis')
    s.capture(label)
    return len(entries)

def check_alternatives(s):
    for wanted in ('FB2', 'EPUB'):
        screen, entries = rows(s, 'Shelf Book (000)')
        target = next((y for y, _ in entries if ''.join(screen.grid[y + 1]).rstrip('│ ').endswith(wanted)), None)
        require(target is not None, 'Alternative format not visible: ' + wanted)
        x = ''.join(screen.grid[target]).index('Shelf Book') + 3
        click_cell(s, x, target + 1)
        waitSettled(s, lambda text: 'ROW OPEN 000 ' + wanted in text, '02-open-alternative-' + wanted)
        s.send(F1)
        waitSettled(s, lambda text: 'Library ' in text and 'Shelf Book 000' in text, '02-return-alternative-' + wanted)
    s.send(HOME)
    waitSettled(s, lambda _: position(s)[0] == 1, '02-alternatives-return-first')

def local(args, out, books, theme, width):
    name = f'local-{theme}-{width}'
    with Session(args, out, name, None, columns=width, rows=args.rows, theme=theme, state=out / (name + '-state'), extra_args=['--library-root', books]) as s:
        waitSettled(s, lambda t: f'{LOCAL_COUNT} books' in t and 'Ready' in t, '01-indexed')
        capacity = check_rows(s, '02-two-lines-and-formats')
        check_alternatives(s)
        s.send(DOWN)
        waitSettled(s, lambda _: position(s)[0] == 2, '03-down-one-publication')
        check_rows(s, '04-two-line-selection')
        s.send(PAGE_DOWN)
        waitSettled(s, lambda _: position(s)[0] == 2 + capacity, '05-page-down')
        check_rows(s, '06-page-scroll-visible-selection')
        s.send(PAGE_UP)
        waitSettled(s, lambda _: position(s)[0] == 2, '07-page-up')
        s.send(END)
        waitSettled(s, lambda _: position(s)[0] == 100, '08-end-first-database-page')
        check_rows(s, '09-end-selection-visible')
        s.send(b'\x1bn')
        waitSettled(s, lambda _: position(s)[0] == 101, '10-next-database-page')
        check_rows(s, '11-second-database-page')
        old = position(s)[0]
        s.send(b'\x1b[<65;6;10M')
        waitSettled(s, lambda _: position(s)[0] > old, '12-wheel-down')
        check_rows(s, '13-wheel-selection')
        selected_after_wheel = position(s)
        s.send(b'\x1b[<64;6;10M')
        waitSettled(s, lambda _: position(s)[0] == old, '13b-wheel-up')
        s.send(b'\x1b[<65;6;10M')
        waitSettled(s, lambda _: position(s) == selected_after_wheel, '13c-wheel-down-restores-selection')
        resize_offset = len(s.child.raw)
        new_width = 112 if width == 48 else 48
        s.resize(new_width, args.rows)
        waitSettled(s, lambda _: b'\x1b[?2026l' in bytes(s.child.raw[resize_offset:]) and position(s) == selected_after_wheel and (s.observe().columns == new_width), '14-resize-retains-selection')
        check_rows(s, '15-resized-metadata')
        screen, entries = rows(s, 'Shelf Book (\\d{3})')
        y, match = entries[-2]
        expected = match[1]
        x = ''.join(screen.grid[y]).index('Shelf Book') + 3
        click_cell(s, x, y + 1, 2)
        waitSettled(s, lambda t: 'Back to list' in t and f'Shelf Book {expected}' in t, '16-right-click-metadata-details')
        s.send(b'\x1b')
        waitSettled(s, lambda t: 'Library ' in t and 'Back to list' not in t, '17-details-return')
        screen, entries = rows(s, 'Shelf Book (\\d{3})')
        y, match = entries[-2]
        expected = match[1]
        x = ''.join(screen.grid[y]).index('Shelf Book') + 3
        click_cell(s, x, y + 1)
        waitSettled(s, lambda t: f'ROW OPEN {expected} FB2' in t, '18-click-metadata-opens-correct-book')
        s.send(F1)
        waitSettled(s, lambda t: 'Library ' in t, '19-return-to-same-page')
        screen, entries = rows(s, 'Shelf Book (\\d{3})')
        y, match = entries[0]
        expected = match[1]
        x = ''.join(screen.grid[y]).index('Shelf Book') + 3
        click_cell(s, x, y)
        waitSettled(s, lambda t: f'ROW OPEN {expected} FB2' in t, '20-click-title-opens-correct-book')
        return {'profile': name, 'passed': True, 'checks': s.checks, 'initial_visible_publications': capacity}

class RemoteFixture:

    def __init__(self):
        self.requests = []
        owner = self

        class Handler(http.server.BaseHTTPRequestHandler):

            def log_message(self, *_):
                pass

            def do_GET(self):
                owner.requests.append(self.path)
                if self.path != '/root':
                    self.send_error(404)
                    return

                def folder(i):
                    return f'<entry><id>urn:folder:{i}</id><title>Browse folder {i}</title><link type="application/atom+xml" href="/folder-{i}"/></entry>'
                entries = folder(0)
                for i in range(12):
                    entries += f'<entry><id>urn:remote:{i}</id><title>Remote Book {i:03d}</title><author><name>Remote Writer {i:03d}</name></author><link rel="http://opds-spec.org/acquisition/open-access" type="application/epub+zip" href="/never.epub"/><link rel="http://opds-spec.org/acquisition/open-access" type="application/x-fictionbook+xml" href="/never.fb2"/></entry>'
                    if i == 3:
                        entries += folder(1)
                body = f'<feed xmlns="http://www.w3.org/2005/Atom"><id>urn:mixed</id><title>Mixed catalogue</title>{entries}</feed>'.encode()
                self.send_response(200)
                self.send_header('Content-Type', 'application/atom+xml')
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                self.wfile.write(body)
        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.server.daemon_threads = True
        self.server.block_on_close = False
        self.url = f'http://127.0.0.1:{self.server.server_port}/root'
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *_):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(2)
        require(not self.thread.is_alive(), 'Owned OPDS server did not stop')

def remote(args, out, theme, width):
    name = f'opds-{theme}-{width}'
    with RemoteFixture() as server:
        with Session(args, out, name, None, columns=width, rows=getattr(args, 'rows', 28), theme=theme, extra_args=['--opds', server.url]) as s:
            waitSettled(s, lambda t: 'Mixed catalogue' in t and 'Ready' in t, '01-mixed-page')
            screen, entries = rows(s, 'Remote Book (\\d{3})')
            require(entries, 'Remote publication missing')
            for y, match in entries:
                details = ''.join(screen.grid[y + 1])
                require(f'Remote Writer {match[1]}' in details and 'EPUB, FB2' in details, 'Remote metadata not on second line')
            folder_y = next((y for y, line in enumerate(screen.grid) if 'Browse folder 0' in ''.join(line)))
            require(entries[0][0] == folder_y + 1, 'Navigation folder gained a blank metadata row')
            s.capture('02-mixed-row-heights')
            capacity = sum(('Browse folder' in ''.join(line) or 'Remote Book' in ''.join(line) for line in screen.grid))
            s.send(PAGE_DOWN)
            waitSettled(s, lambda _: position(s)[0] == 1 + capacity, '03-mixed-page-down')
            current = s.observe()
            previous_position = position(s)[0]
            previous_capacity = sum(('Browse folder' in ''.join(line) or 'Remote Book' in ''.join(line) for line in current.grid))
            expected_up = max(1, previous_position - previous_capacity)
            s.send(PAGE_UP)
            waitSettled(s, lambda _: position(s)[0] == expected_up, '04-mixed-page-up')
            screen, entries = rows(s, 'Remote Book (\\d{3})')
            y, match = entries[1]
            wanted = match[1]
            x = ''.join(screen.grid[y]).index('Remote Book') + 3
            click_cell(s, x, y + 1)
            waitSettled(s, lambda t: 'Download EPUB' in t and f'Remote Book {wanted}' in t, '05-click-remote-metadata-chooses-correct-book')
            clickCaption(s, 'Back')
            waitSettled(s, lambda t: 'Mixed catalogue' in t and 'Remote Book' in t, '06-back-retains-publication')
            require(server.requests == ['/root'], 'Navigation or metadata click fetched the wrong endpoint')
            return {'profile': name, 'passed': True, 'checks': s.checks, 'requests': server.requests}

def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--exe', type=Path, required=True, help='Existing native Reader executable; never built by this tool.')
    p.add_argument('--evidence-dir', type=Path, required=True, help='New owned directory; must not exist.')
    p.add_argument('--conpty-dll', type=Path, help='Existing modern Windows runtime; omitted uses the system runtime.')
    p.add_argument('--scope', choices=['local', 'opds', 'all'], default='all', help='Interaction group, default all.')
    p.add_argument('--theme', choices=['dark', 'light', 'all'], default='all', help='Theme matrix, default both.')
    p.add_argument('--columns', type=int, choices=[48, 112], help='One width; omitted checks both.')
    p.add_argument('--rows', type=int, choices=[20, 28], default=28, help='Terminal height, default 28.')
    args = p.parse_args()
    try:
        out = args.evidence_dir.resolve()
        out.mkdir(parents=True, exist_ok=False)
        books = fixtures(out) if args.scope != 'opds' else None
        results = []
        for theme in ['dark', 'light'] if args.theme == 'all' else [args.theme]:
            for width in [48, 112] if args.columns is None else [args.columns]:
                if args.scope != 'opds':
                    results.append(local(args, out, books, theme, width))
                if args.scope != 'local':
                    results.append(remote(args, out, theme, width))
        (out / 'summary.json').write_text(json.dumps({'passed': True, 'profiles': results, 'physical_pixels_verified': False}, indent=2))
        print(f"Passed {len(results)} library row profiles; {sum((len(r['checks']) for r in results))} observations.")
        return 0
    except Exception as error:
        traceback.print_exc()
        return 1
if __name__ == '__main__':
    raise SystemExit(main())
