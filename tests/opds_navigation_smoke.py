# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Focused OPDS keyboard/error regression through real Reader terminal output.

Run: python tests/opds_navigation_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR
Uses an owned loopback HTTP server and isolated --no-state Reader children. Writes
original fixtures, VT bytes, input traces, text/color snapshots and summary JSON.
No public catalogues, user state, downloads or external renderer are accessed.
--scenario selects navigation, errors, depth or all (default); --conpty-dll selects
an existing modern Windows runtime. Exit0 pass/help,1 assertion/I/O/runtime error,
2 invalid arguments. Screens are reconstructed cells, not physical terminal pixels.
"""
from __future__ import annotations
import argparse
import collections
import hashlib
import http.server
import json
from pathlib import Path
import sys
import threading
import urllib.parse
sys.dont_write_bytecode = True
from native_smoke import require
from reader_ui_smoke import Session, clickCaption, editField

ATOM = 'http://www.w3.org/2005/Atom'
TAB = b'\t'
BACKTAB = b'\x1b[Z'
UP, DOWN, LEFT, RIGHT = b'\x1b[A', b'\x1b[B', b'\x1b[D', b'\x1b[C'
HOME, ENTER, ESCAPE, MENU = b'\x1b[H', b'\r', b'\x1b', b'\x1bOQ'


def feed(title, rows=(), search=True):
    entries = ''.join(f'<entry><id>urn:{index}</id><title>{name}</title>'
                      f'<link type="application/atom+xml" href="{address}"/></entry>'
                      for index, (name, address) in enumerate(rows))
    search_link = '<link rel="search" type="application/atom+xml" href="/search?q={searchTerms}"/>' if search else ''
    return (f'<feed xmlns="{ATOM}"><id>urn:fixture</id><title>{title}</title>'
            f'{search_link}{entries}</feed>').encode('utf-8')


class Fixture:
    """Original bounded loopback feeds; requests and listener belong to this fixture."""
    def __init__(self):
        self.requests = []
        self.lock = threading.Lock()
        self.recovery = collections.Counter()
        self.slow_started = threading.Event()
        self.slow_release = threading.Event()
        fixture = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_GET(self):
                with fixture.lock:
                    fixture.requests.append(self.path)
                path = urllib.parse.urlsplit(self.path).path
                kind, status = 'application/atom+xml', 200
                if path == '/declaration':
                    body = b'<?xml version="1.0" encoding="UTF-8"?>'
                elif path == '/html':
                    body, kind = b'<html><body>Temporarily unavailable', 'text/html'
                elif path == '/truncated':
                    body = f'<feed xmlns="{ATOM}"><entry>'.encode()
                elif path == '/recover':
                    with fixture.lock:
                        fixture.recovery[self.path] += 1
                        count = fixture.recovery[self.path]
                    body = b'' if count == 1 else feed('Recovered catalogue')
                elif path == '/slow':
                    fixture.slow_started.set()
                    fixture.slow_release.wait(12)
                    body = feed('Slow completed')
                elif path == '/formats':
                    body = (f'<entry xmlns="{ATOM}"><id>urn:formats</id><title>Two formats</title>'
                            '<link rel="http://opds-spec.org/acquisition/open-access" '
                            'type="application/epub+zip" href="/never-download.epub"/>'
                            '<link rel="http://opds-spec.org/acquisition/open-access" '
                            'type="application/x-fictionbook+xml" href="/never-download.fb2"/></entry>').encode()
                elif path == '/mislabeled':
                    body, kind = feed('Mislabeled Atom accepted'), 'text/html'
                elif path == '/nosearch':
                    body = feed('No search advertised', [('No search child', '/nosearch')], search=False)
                elif path.startswith('/depth/') or path == '/root':
                    depth = int(path.rsplit('/', 1)[-1]) if path.startswith('/depth/') else 0
                    token = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query).get('case', ['0'])[0]
                    body = feed(f'Fixture depth {depth:02d}', [
                        (f'Next folder {depth + 1:02d}', f'/depth/{depth + 1}'),
                        ('Broken declaration', '/declaration'), ('HTML response', '/html'),
                        ('Truncated XML', '/truncated'), ('Recoverable catalogue', f'/recover?case={token}'),
                        ('Delayed catalogue', '/slow'), ('Two formats', '/formats'),
                        ('Encoded child', 'relative/%D1%91%D0%B6?q=a%20b&amp;n=1'),
                        ('Mislabeled Atom', '/mislabeled')])
                    body = body.replace(b'<link type="application/atom+xml" href="/formats"/>',
                                        b'<link rel="http://opds-spec.org/acquisition/open-access" '
                                        b'type="application/epub+zip" href="/never-download.epub"/>'
                                        b'<link rel="http://opds-spec.org/acquisition/open-access" '
                                        b'type="application/x-fictionbook+xml" href="/never-download.fb2"/>')
                elif '/relative/' in path:
                    body = feed('Encoded child loaded')
                else:
                    body, status = b'Not found', 404
                self.send_response(status)
                self.send_header('Content-Type', kind)
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                try:
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                    pass

        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
        self.server.daemon_threads = True
        self.server.block_on_close = False
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.url = f'http://127.0.0.1:{self.server.server_port}'

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *_):
        self.slow_release.set()
        self.server.shutdown()
        self.server.server_close()
        self.thread.join(timeout=2)


def focused_button(session, caption):
    screen = session.observe()
    focused_background = '#88c0d0' if session.theme == 'dark' else '#1e6699'
    for y, row in enumerate(screen.grid):
        line = ''.join(row)
        if f'[ {caption} ]' in line:
            x = line.index(f'[ {caption} ]') + 2
            return screen.colors[y][x][1] == focused_background
    return False


def key(session, packet, label, predicate):
    session.send(packet)
    session.wait(predicate, label)


def select_row(session, index):
    session.send(HOME + DOWN * index)
    session.wait(lambda t: f'OPDS {index + 1}/9' in t, f'select-row-{index}')


def focus_button(session, caption, label):
    for _ in range(16):
        if focused_button(session, caption):
            session.capture(label)
            return
        session.send(TAB)
        session.child.settle()
    raise AssertionError(f'Could not reach {caption} with bounded OPDS focus traversal')


def navigation(args, out, server, theme, columns, profile):
    name = f'navigation-{theme}-{columns}-{profile}'
    with Session(args, out, name, None, columns=columns, rows=28, theme=theme,
                 extra_args=['--opds', server.url + '/root', '--keymap', profile]) as s:
        s.theme = theme
        s.wait(lambda t: 'Next folder 01' in t, '01-loaded')
        key(s, TAB, '02-tab-stays-in-opds', lambda _: focused_button(s, 'Catalogues'))
        key(s, RIGHT, '03-right-back', lambda _: focused_button(s, 'Back'))
        key(s, DOWN, '04-down-local', lambda _: focused_button(s, 'Local books'))
        key(s, BACKTAB, '05-reverse-back', lambda _: focused_button(s, 'Back'))
        key(s, ESCAPE + DOWN, '06-results-arrow', lambda t: 'OPDS 2/9' in t)
        key(s, TAB + BACKTAB + DOWN, '07-local-wrap-reverse', lambda t: 'OPDS 3/9' in t)
        # Alt+F is shared by all profiles; editor cursor keys must not become focus navigation.
        s.send(b'\x1bfabc' + LEFT + b'X')
        s.wait(lambda t: 'abXc' in t, '08-editor-left-preserved')
        key(s, ESCAPE + DOWN, '09-editor-escape-results', lambda t: 'OPDS 4/9' in t)
        key(s, MENU, '10-menu-accessible', lambda t: 'Menu / Tab focus' in t)
        key(s, b'\x1bOP', '11-library-return', lambda t: 'Menu / Tab focus' not in t and 'Next folder 01' in t)
        # Enter a non-first child, return and ensure parent selection survives.
        select_row(s, 7)
        key(s, ENTER, '12-encoded-child', lambda t: 'Encoded child loaded' in t)
        clickCaption(s, 'Back')
        s.wait(lambda t: 'Next folder 01' in t and 'OPDS 8/9' in t, '13-parent-selection')
        select_row(s, 6)
        key(s, ENTER, '14-format-choice', lambda t: 'Download EPUB' in t and 'OPDS 1/2' in t)
        clickCaption(s, 'Back')
        s.wait(lambda t: 'OPDS 7/9' in t and 'Two formats' in t, '15-back-publication')
        key(s, ENTER, '16-reopen-first-format', lambda t: 'Download EPUB' in t and 'OPDS 1/2' in t)
        return s.checks


def check_error_presentation(session):
    """Observe grouping and theme emphasis, including a focus-within frame; no pixel claim."""
    screen = session.observe()
    lines = [''.join(row) for row in screen.grid]
    row = next(i for i, line in enumerate(lines) if 'Catalogue request failed' in line)
    column = lines[row].index('Catalogue')
    title = screen.colors[row][column]
    body = screen.colors[row + 1][1]
    paper = screen.colors[0][0]
    frame = screen.colors[row - 1][0]
    require(title[2] and title[0] != paper[0], 'Diagnostic title has no distinct emphasis')
    require(body[0] == paper[0] and body[1] != paper[1], 'Diagnostic lacks a readable grouped surface')
    require(frame[:2] == (title[0], body[1]), 'Focus-within changed the diagnostic frame color or surface')
    require(not lines[row - 2].strip(), 'Diagnostic touches the search controls')
    retry_row = next(i for i, line in enumerate(lines[row:], row) if '[ Retry ]' in line)
    for y in range(row, retry_row + 1):
        retry_start = lines[y].find('[ Retry ]')
        for x in range(1, screen.columns - 1):
            if y == retry_row and retry_start <= x < retry_start + len('[ Retry ]'):
                continue  # Focused action has its own intentional accent surface.
            require(screen.colors[y][x][1] == body[1], 'Diagnostic surface breaks into separate text strips')



def errors(args, out, server, theme, columns):
    token = f'{theme}-{columns}'
    book = out / f'plain-{token}.txt'
    book.write_text('Original fixture text for the global Find command.', encoding='utf-8')
    with Session(args, out, f'errors-{token}', book, columns=columns, rows=28, theme=theme,
                 extra_args=['--opds', server.url + '/root?case=' + token]) as s:
        s.theme = theme
        s.wait(lambda t: 'Next folder 01' in t, '01-loaded')
        for index, reason, label in [(1, 'No OPDS catalogue document', 'declaration'),
                                     (2, 'HTML page', 'html'), (3, 'Malformed or incomplete', 'truncated')]:
            select_row(s, index)
            key(s, ENTER, '02-' + label, lambda t: 'Catalogue request failed' in t and reason in t)
            check_error_presentation(s)
            require(f'OPDS {index + 1}/9' in s.text(), 'Failed request lost selected row')
            require('Next folder 01' in s.text(), 'Failed request discarded usable parent')
        select_row(s, 4)
        key(s, ENTER, '03-recoverable', lambda t: 'Catalogue request failed' in t and 'No OPDS catalogue document' in t)
        focus_button(s, 'Retry', '04-retry-keyboard-focus')
        check_error_presentation(s)
        key(s, ENTER, '05-retry-recovers', lambda t: 'Recovered catalogue' in t and 'Catalogue request failed' not in t)
        clickCaption(s, 'Back')
        s.wait(lambda t: 'Next folder 01' in t and 'OPDS 5/9' in t, '06-retry-parent-retained')
        select_row(s, 8)
        key(s, ENTER, '07-mislabeled-valid-atom', lambda t: 'Mislabeled Atom accepted' in t)
        clickCaption(s, 'Back')
        s.wait(lambda t: 'Next folder 01' in t, '08-back-root')
        server.slow_started.clear()
        server.slow_release.clear()
        select_row(s, 5)
        s.send(ENTER)
        s.wait(lambda t: 'Loading' in t and 'Cancel' in t, '09-busy')
        require(server.slow_started.wait(2), 'Did not start the owned slow HTTP request')
        s.send(b'\x06\x1bf')
        s.idle()
        require(s.child.alive() and 'Loading' in s.text(), 'Busy Ctrl+F focused a disabled editor or lost the session')
        s.capture('09-busy-find-safe')
        key(s, TAB, '10-busy-home-focus', lambda _: focused_button(s, 'Catalogues'))
        key(s, RIGHT, '10-busy-skip-disabled-back', lambda _: focused_button(s, 'Local books'))
        key(s, RIGHT, '10-cancel-focus', lambda _: focused_button(s, 'Cancel'))
        key(s, ENTER, '11-cancelled', lambda t: 'cancelled' in t.lower() and 'Loading' not in t)
        server.slow_release.set()
        require('Next folder 01' in s.text() and 'Retry' not in s.text(), 'Cancellation lost parent or offered unintended retry')
        s.resize(48 if columns > 48 else 112, 28)
        s.wait(lambda t: 'Next folder 01' in t and 'cancelled' in t.lower(), '12-resize-error')
        return s.checks


def disabled_search(args, out, server, theme):
    with Session(args, out, f'disabled-search-{theme}', None, columns=48, rows=28, theme=theme,
                 extra_args=['--opds', server.url + '/nosearch']) as s:
        s.theme = theme
        s.wait(lambda t: 'No search child' in t, '01-no-search')
        key(s, TAB, '02-home', lambda _: focused_button(s, 'Catalogues'))
        key(s, RIGHT, '03-back', lambda _: focused_button(s, 'Back'))
        key(s, RIGHT, '04-local', lambda _: focused_button(s, 'Local books'))
        s.send(RIGHT)
        s.child.settle()
        before = server.requests.count('/nosearch')
        s.send(ENTER)
        s.wait(lambda _: server.requests.count('/nosearch') > before, '05-disabled-editor-find-skipped')
        s.wait(lambda t: 'No search child' in t and 'Loading' not in t, '06-child-ready')
        return s.checks


def retry_safety(args, out, server, theme):
    keymap = out / f'retry-keys-{theme}.xml'
    keymap.write_text('<keymap version="1" profile="standard"><bind command="opds-retry" '
                      'context="global" keys="F6"/></keymap>', encoding='utf-8')
    downloads = out / f'failed-download-{theme}'
    downloads.mkdir()
    with Session(args, out, f'retry-safety-{theme}', None, columns=48, rows=28, theme=theme,
                 extra_args=['--opds', server.url + '/root', '--download-dir', downloads,
                             '--keymap-file', keymap]) as s:
        s.wait(lambda t: 'Next folder 01' in t, '01-loaded')
        select_row(s, 6)
        key(s, ENTER, '02-formats', lambda t: 'Download EPUB' in t)
        key(s, ENTER, '03-failed-acquisition', lambda t: 'HTTP status 404' in t)
        require('Retry' not in s.text(), 'Failed acquisition exposed Retry')
        before = len(server.requests)
        s.send(b'\x1b[17~')
        s.idle()
        require(len(server.requests) == before, 'Retry repeated an acquisition')
        require(not list(downloads.iterdir()), 'Failed download left an owned partial file')
        s.capture('04-no-acquisition-retry')
        clickCaption(s, 'Catalogues')
        s.wait(lambda t: 'OPDS catalogues' in t, '05-manager')
        clickCaption(s, 'New')
        s.wait(lambda t: 'Cancel edit' in t and 'URL' in t, '06-new-bookmark')
        editField(s, 'Name', 'Rejected bookmark')
        editField(s, 'URL', 'file:///not-allowed')
        clickCaption(s, 'Save')
        s.wait(lambda t: 'Catalogue request failed' in t and 'Cancel edit' in t, '07-invalid-save')
        require('Retry' not in s.text(), 'Failed bookmark write exposed Retry')
        before = len(server.requests)
        s.send(b'\x1b[17~')
        s.idle()
        require(len(server.requests) == before, 'Retry after invalid Save contacted a server')
        s.capture('08-no-bookmark-retry')
        return s.checks


def depth(args, out, server, theme):
    with Session(args, out, f'depth-{theme}', None, columns=48, rows=28, theme=theme,
                 extra_args=['--opds', server.url + '/depth/0']) as s:
        s.wait(lambda t: 'Next folder 01' in t, 'depth-00')
        for level in range(1, 22):
            key(s, ENTER, f'depth-{level:02d}', lambda t: f'Next folder {level + 1:02d}' in t)
        # Only retained Back history is bounded; forward catalogue depth is not.
        for level in range(20, 4, -1):
            clickCaption(s, 'Back')
            s.wait(lambda t: f'Next folder {level + 1:02d}' in t, f'back-{level:02d}')
        return s.checks


def regression(args, evidence):
    """Called by reader_ui_smoke.opds: own a compact CI subset, write nested evidence, propagate failures.

    Reuses the caller's existing executable/runtime. No compilation or external network.
    The standalone CLI additionally expands all theme/width/keymap combinations.
    """
    out = evidence / 'opds-focus-errors'
    out.mkdir()
    checks = []
    with Fixture() as server:
        try:
            for theme, width, profile in [('dark', 48, 'standard'), ('light', 112, 'standard'),
                                          ('dark', 48, 'vim'), ('dark', 48, 'emacs')]:
                checks += navigation(args, out, server, theme, width, profile)
            for theme in ['dark', 'light']:
                checks += errors(args, out, server, theme, 48)
                checks += disabled_search(args, out, server, theme)
            checks += retry_safety(args, out, server, 'dark')
            checks += depth(args, out, server, 'dark')
        finally:
            (out / 'requests.json').write_text(json.dumps(server.requests, indent=2), encoding='utf-8')
        require(sum('never-download' in path for path in server.requests) == 1,
                'Compact regression unexpectedly acquired or retried a book')
    return checks


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Existing native Reader executable; never compiled by this test.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New directory for isolated fixtures and observations.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing modern ConPTY DLL on Windows; default system runtime.')
    parser.add_argument('--scenario', choices=['navigation', 'errors', 'depth', 'all'], default='all', help='Focused group; default all.')
    args = parser.parse_args()
    try:
        out = args.evidence_dir.resolve()
        out.mkdir(parents=True, exist_ok=False)
        checks = []
        with Fixture() as server:
            try:
                for theme in ['dark', 'light']:
                    for columns in [48, 112]:
                        if args.scenario in ('navigation', 'all'):
                            for profile in ['standard', 'vim', 'emacs']:
                                checks += navigation(args, out, server, theme, columns, profile)
                        if args.scenario in ('errors', 'all'):
                            checks += errors(args, out, server, theme, columns)
                    if args.scenario in ('errors', 'all'):
                        checks += retry_safety(args, out, server, theme)
                    if args.scenario in ('navigation', 'all'):
                        checks += disabled_search(args, out, server, theme)
                    if args.scenario in ('depth', 'all'):
                        checks += depth(args, out, server, theme)
            finally:
                (out / 'requests.json').write_text(json.dumps(server.requests, indent=2), encoding='utf-8')
            require('/relative/%D1%91%D0%B6?q=a%20b&n=1' in server.requests or args.scenario not in ('navigation', 'all'),
                    'Feed-provided relative UTF-8 URL was changed or double-encoded')
            require(sum('never-download' in path for path in server.requests) == (2 if args.scenario in ('errors', 'all') else 0),
                    'Unexpected acquisition count; browsing or retry downloaded a book')
        summary = {'passed': True, 'checks': checks, 'physical_pixels_verified': False,
                   'exe_sha256': hashlib.sha256(args.exe.read_bytes()).hexdigest()}
        (out / 'summary.json').write_text(json.dumps(summary, indent=2), encoding='utf-8')
        print(f'Passed {len(checks)} OPDS terminal observations.')
    except Exception as error:
        print(f'{type(error).__name__}: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
