# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Verify Open/Download labels and reuse of acquired OPDS books.

python tests/opds_acquisition_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR
Uses original FB2 bytes, an owned loopback catalogue, isolated state/downloads and
hidden Reader children; never accesses public providers, user books or user state.
The default matrix checks dark/light at 48/112 columns, including a fresh process. --theme/--columns restrict it;
--conpty-dll selects an existing modern Windows runtime, otherwise system runtime.
Checks list/card labels before and after acquisition, zero repeated book requests,
unchanged cached bytes/acquisition rows, missing-file recovery and late removal.
The dark 48-column profile also temporarily renames a table in its OWN fixture database to
verify graceful availability-query failure and worker recovery; restoration runs
in finally. Writes VT/input traces, color/text frames, request logs and summaries.
Initial cards also verify the toolbar rule and section gap; --rows 20|28 selects height (default 28).
The helper does not build Reader. Exit 0 pass/help, 1 assertion/runtime/I/O failure,
2 invalid arguments. --help needs no inputs, creates no fixtures and starts no app.
Captures reconstruct terminal cells, not physical Windows Terminal screenshots/FPS.
"""
from __future__ import annotations
import argparse
import hashlib
import http.server
import json
import sqlite3
import sys
import threading
import traceback
from pathlib import Path
sys.dont_write_bytecode = True
from native_smoke import require
from reader_ui_smoke import Session, waitSettled, clickCaption, book_bytes, checkCardSections

ENTER = b'\r'
F1 = b'\x1bOP'
DETAILS = b'\x1bi'
TITLE = 'Provider Named Book'
BODY = 'OPDS ORIGINAL READING BODY'

class Catalogue:
    """Own one fixture listener; retain exact requested paths, never user traffic."""
    def __init__(self, port=0):
        self.requests = []
        self.lock = threading.Lock()
        self.reject_book = False
        owner = self
        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass
            def do_GET(self):
                with owner.lock:
                    owner.requests.append(self.path)
                if self.path == '/root':
                    body = ('<feed xmlns="http://www.w3.org/2005/Atom"><id>urn:open-cache</id>'
                            '<title>Local-copy catalogue</title><entry><id>urn:book:123</id>'
                            f'<title>{TITLE}</title><author><name>Fixture Author</name></author>'
                            '<summary>Original book used to verify explicit local opening.</summary>'
                            '<link rel="http://opds-spec.org/acquisition/open-access" '
                            'type="application/x-fictionbook+xml" href="/book.fb2"/>'
                            '<link rel="http://opds-spec.org/acquisition/open-access" '
                            'type="application/epub+zip" href="/never.epub"/>'
                            '</entry></feed>').encode()
                    kind, status = 'application/atom+xml', 200
                elif self.path == '/book.fb2' and not owner.reject_book:
                    body, kind, status = book_bytes(), 'application/x-fictionbook+xml', 200
                else:
                    body, kind, status = b'Unexpected or deliberately rejected fixture request', 'text/plain', 503
                self.send_response(status)
                self.send_header('Content-Type', kind)
                self.send_header('Content-Length', str(len(body)))
                self.end_headers()
                try:
                    self.wfile.write(body)
                except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                    pass
        self.server = http.server.ThreadingHTTPServer(('127.0.0.1', port), Handler)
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
        require(not self.thread.is_alive(), 'Owned OPDS listener did not stop')
    def book_requests(self):
        with self.lock:
            return self.requests.count('/book.fb2')

def acquisitions(state):
    with sqlite3.connect(f'{(state / "library.sqlite").as_uri()}?mode=ro', uri=True) as db:
        return db.execute('SELECT * FROM opds_acquisitions ORDER BY publication').fetchall()

def rename_table(state, restore):
    with sqlite3.connect(state / 'library.sqlite') as db:
        db.execute('ALTER TABLE ' + ('opds_acquisitions_fixture_hold RENAME TO opds_acquisitions' if restore else
                                    'opds_acquisitions RENAME TO opds_acquisitions_fixture_hold'))

def open_after_restart(args, out, name, state, downloads, server, theme, columns):
    files = list(downloads.glob('*'))
    require(len(files) == 1, 'Persisted fixture must contain exactly one local copy')
    book = files[0]
    digest = hashlib.sha256(book.read_bytes()).hexdigest()
    rows_before = acquisitions(state)
    requests_before = server.book_requests()
    server.reject_book = True
    with Session(args, out, name + '-restart', None, columns=columns, rows=getattr(args, 'rows', 28), theme=theme, state=state,
                 extra_args=['--opds', server.url, '--download-dir', downloads]) as session:
        waitSettled(session, lambda text: TITLE in text and 'Ready' in text, '20-restart-book-list')
        session.send(ENTER)
        waitSettled(session, lambda text: 'Open FB2' in text and 'Download EPUB' in text,
                    '21-restart-open-label')
        session.send(DETAILS)
        waitSettled(session, lambda text: '[ Open FB2 ]' in text and 'Back to list' in text,
                    '22-restart-open-card')
        checkCardSections(session, '22-restart-card-sections')
        session.send(ENTER)
        waitSettled(session, lambda text: BODY in text, '23-restart-cached-reading')
        require(server.book_requests() == requests_before, 'Fresh process downloaded an available local copy')
        require(hashlib.sha256(book.read_bytes()).hexdigest() == digest and acquisitions(state) == rows_before,
                'Fresh cached Open changed file bytes or acquisition records')
        result = {'passed': True, 'book_requests': 0, 'book_sha256': digest, 'checks': list(session.checks)}
        (session.folder / 'result.json').write_text(json.dumps(result, indent=2))
        return result

def cached_acquisition(args, out, theme, columns, *, storage_fault=False):
    name = f'acquisition-{theme}-{columns}'
    state, downloads = out / (name + '-state'), out / (name + '-downloads')
    result = {'profile': name, 'passed': False, 'storage_fault': storage_fault}
    with Catalogue() as server:
        try:
            with Session(args, out, name, None, columns=columns, rows=getattr(args, 'rows', 28), theme=theme, state=state,
                         extra_args=['--opds', server.url, '--download-dir', downloads]) as s:
                def wait(predicate, label):
                    waitSettled(s, predicate, label)
                    if 'card' in label:
                        checkCardSections(s, label + '-sections')
                def formats(label, expected):
                    wait(lambda text: 'OPDS 1/2' in text and 'Loading' not in text and TITLE in text, label)
                    require(expected in s.text() and 'Download EPUB' in s.text(),
                            'Incorrect acquired/unacquired format label: expected ' + expected)
                def return_formats(label):
                    s.send(F1)
                    formats(label, 'Open FB2')
                def reenter(label, expected):
                    clickCaption(s, 'Back')
                    wait(lambda text: 'OPDS 1/1' in text and TITLE in text and 'Ready' in text, label + '-list')
                    s.send(ENTER)
                    formats(label, expected)
                wait(lambda text: TITLE in text and 'Ready' in text, '01-book-list')
                s.send(ENTER)
                formats('02-before-acquisition', 'Download FB2')
                s.send(DETAILS)
                wait(lambda text: '[ Download FB2 ]' in text and 'Back to list' in text, '03-download-card')
                s.send(ENTER)
                wait(lambda text: BODY in text, '04-first-download-reading')
                require(server.book_requests() == 1, 'Initial acquisition request count differs')
                files = list(downloads.glob('*'))
                require(len(files) == 1 and files[0].suffix == '.fb2', 'Initial acquisition left extra files')
                book = files[0]
                require(book.resolve().parent == downloads.resolve() and book.read_bytes() == book_bytes(),
                        'Fixture acquisition path or bytes differ')
                digest = hashlib.sha256(book.read_bytes()).hexdigest()
                rows_before = acquisitions(state)
                return_formats('05-after-acquisition-open-label')
                s.send(DETAILS)
                wait(lambda text: '[ Open FB2 ]' in text and 'Back to list' in text, '06-open-card')
                server.reject_book = True
                s.send(ENTER)
                wait(lambda text: BODY in text, '07-cached-reading-no-download')
                require(server.book_requests() == 1, 'Cached Open requested the book again')
                require(hashlib.sha256(book.read_bytes()).hexdigest() == digest and acquisitions(state) == rows_before,
                        'Cached Open modified acquired bytes or acquisition records')
                return_formats('08-cached-return-open')
                reenter('09-reentered-open', 'Open FB2')
                result['cached_open_book_requests'] = 0
                result['cached_bytes_and_acquisition_rows_identical'] = True
                if storage_fault:
                    renamed = False
                    try:
                        rename_table(state, False)
                        renamed = True
                        reenter('10-unavailable-cache-hint-download', 'Download FB2')
                        s.send(ENTER)
                        wait(lambda text: 'Catalogue request failed' in text and 'Download FB2' in text,
                             '11-authoritative-storage-error-retains-page')
                    finally:
                        if renamed:
                            rename_table(state, True)
                    reenter('12-worker-recovers-open', 'Open FB2')
                    require(server.book_requests() == 1, 'Storage hint failure attempted a book download')
                    result['storage_fault_worker_recovered'] = True
                book.unlink()
                reenter('13-missing-copy-download', 'Download FB2')
                s.send(DETAILS)
                wait(lambda text: '[ Download FB2 ]' in text and 'Back to list' in text,
                     '14-missing-copy-download-card')
                server.reject_book = False
                s.send(ENTER)
                wait(lambda text: BODY in text, '15-missing-copy-downloaded')
                require(server.book_requests() == 2 and book.read_bytes() == book_bytes(),
                        'Missing copy did not recover with exactly one acquisition')
                return_formats('16-recovered-open')
                s.send(DETAILS)
                wait(lambda text: '[ Open FB2 ]' in text and 'Back to list' in text, '17-open-card-before-late-removal')
                book.unlink()
                s.send(ENTER)
                wait(lambda text: BODY in text, '18-late-removal-rechecked')
                require(server.book_requests() == 3 and book.read_bytes() == book_bytes(),
                        'Activation trusted a stale availability hint')
                require(len(list(downloads.glob('*'))) == 1, 'Recovery created duplicate or partial files')
                return_formats('19-final-open-label')
                result.update(checks=list(s.checks), initial_acquisitions=1, explicit_missing_copy_acquisitions=2,
                              final_file_count=1, book_sha256=digest)
            restarted = open_after_restart(args, out, name, state, downloads, server, theme, columns)
            result['checks'] += restarted['checks']
            result['fresh_process_book_requests'] = restarted['book_requests']
            result['passed'] = True
        finally:
            result['requests'] = server.requests
            folder = out / name
            if folder.exists():
                (folder / 'result.json').write_text(json.dumps(result, indent=2))
    return result

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Existing Reader executable; no builds.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New owned evidence directory; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing modern Windows runtime; default system runtime.')
    parser.add_argument('--theme', choices=['dark', 'light', 'all'], default='all', help='Default both themes.')
    parser.add_argument('--columns', type=int, choices=[48, 112], help='Omit to check both widths.')
    parser.add_argument('--rows', type=int, choices=[20, 28], default=28, help='Terminal rows, default 28.')
    args = parser.parse_args()
    try:
        out = args.evidence_dir.resolve()
        out.mkdir(parents=True, exist_ok=False)
        profiles = []
        for theme in (['dark', 'light'] if args.theme == 'all' else [args.theme]):
            for columns in ([48, 112] if args.columns is None else [args.columns]):
                profiles.append(cached_acquisition(args, out, theme, columns,
                                                   storage_fault=theme == 'dark' and columns == 48))
        (out / 'summary.json').write_text(json.dumps({'passed': True, 'profiles': profiles,
                                                     'physical_pixels_verified': False}, indent=2))
        print(f'Passed {len(profiles)} acquisition profiles; {sum(len(p["checks"]) for p in profiles)} observations.')
        return 0
    except Exception:
        traceback.print_exc()
        return 1
if __name__ == '__main__':
    raise SystemExit(main())
