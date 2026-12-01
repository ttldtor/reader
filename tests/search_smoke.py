# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Hidden Reader search checks on Windows ConPTY or Linux PTY.
Run: python tests/search_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Creates original EPUB fixtures and private VT/text/JSON evidence, no reading state.
Only owned processes are closed; no GUI or physical pixel verification.
Exit 0 pass/help, 1 assertion/runtime failure, 2 invalid arguments.
"""
from __future__ import annotations
import argparse
import json
import os
from pathlib import Path
import re
import sys
import zipfile
sys.dont_write_bytecode = True
from native_smoke import synthetic_graphics_profile


def fixture(path, replacement=False):
    title = "SECOND SEARCH BOOK" if replacement else "Search fixture"
    body = '<h1>' + title + '</h1><p>OPENING READING TEXT</p>'
    for index in range(70):
        body += '<p>Paragraph ' + str(index) + ' ordinary reading text.</p>'
        if index == 15 and not replacement:
            body += '<p>FIRST <b>nee</b>dle alpha and wrap crossing test.</p>'
        if index == 35 and not replacement:
            body += '<p>SECOND needle beta; портал; cafe&#x301;.</p>'
        if index == 55 and not replacement:
            body += '<pre>CODE\tneedle = 42\n    print(needle_value)</pre>'
    body += '<p>LAST READING TEXT</p>'
    container = '<?xml version="1.0"?><container xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/></rootfiles></container>'
    opf = '<package xmlns="http://www.idpf.org/2007/opf" version="3.0"><metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:title>' + title + '</dc:title></metadata><manifest><item id="body" href="book.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="body"/></spine></package>'
    with zipfile.ZipFile(path, 'w') as archive:
        archive.writestr('mimetype', 'application/epub+zip')
        archive.writestr('META-INF/container.xml', container)
        archive.writestr('book.opf', opf)
        archive.writestr('book.xhtml', '<html xmlns="http://www.w3.org/1999/xhtml"><head><title>' + title + '</title></head><body>' + body + '</body></html>')


def run(args):
    from native_smoke import reading_mark, require
    if os.name == 'nt':
        from native_smoke import ConPty
    else:
        from posix_smoke import PtyReader
    evidence = args.evidence_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=False)
    first, second = evidence / 'search.epub', evidence / 'second.epub'
    fixture(first)
    fixture(second, True)
    command = [args.exe.resolve(), '--cell-size', '10x20', '--columns', '40', '--alignment', 'justify', '--no-state', first]
    session = None
    checks = []
    try:
        if os.name == 'nt':
            session = ConPty(command, 100, 24, conpty_dll=args.conpty_dll)
            text = session.text
        else:
            session = PtyReader(command, columns=100, rows=24)
            text = session.screen.text
        def wait(predicate, label):
            session.wait(predicate, label)
            session.settle()
            (evidence / (label + '.txt')).write_text(text(), encoding='utf-8')
            checks.append(label)
        def query(value):
            session.send(b'\x01' + value.encode('utf-8'))
        def count(ordinal):
            # FindBar summary owns the count; source also contains digits.
            return lambda t: bool(re.search(r'\b' + str(ordinal) + r'\s+of\s+4\b', t))
        wait(lambda t: 'OPENING READING TEXT' in t and reading_mark(t) == (1, 0), 'initial')
        session.send(b'\x06')
        wait(lambda t: 'Clear' in t and 'Clear' in t, 'find-open')
        session.send(b'needle')
        wait(lambda t: 'FIRST' in t and count(1)(t) and reading_mark(t) > (1, 0), 'first-match')
        first_row = reading_mark(text())
        require(b'48;2;235;203;139' in bytes(session.raw), 'Selected match color absent from VT')
        session.send(b'\x1bOR')
        wait(lambda t: 'SECOND' in t and count(2)(t) and reading_mark(t) > first_row, 'next-match')
        session.send(b'\x1b[1;2R')
        wait(lambda t: 'FIRST' in t and count(1)(t) and reading_mark(t) == first_row, 'previous-match')
        session.send(b'\x1b')
        wait(lambda t: 'Clear' not in t and 'OPENING READING TEXT' in t and reading_mark(t) == (1, 0), 'cancel-restores-origin')
        session.send(b'\x06')
        wait(lambda t: 'FIRST' in t and count(1)(t), 'reopen-retains-query')
        session.send(b'\r')
        wait(lambda t: 'Clear' not in t and 'FIRST' in t and reading_mark(t) > (1, 0), 'enter-keeps-position')
        session.send(b'\x06')
        wait(lambda t: 'Clear' in t, 'unicode-open')
        session.send(b'\x01\x7f')
        session.send('портал'.encode('utf-8'))
        wait(lambda t: 'SECOND' in t and bool(re.search(r'\b1\s+of\s+1\b', t)), 'unicode-match')
        session.send(b'\x01\x7fPORTAL_NOT_PRESENT')
        wait(lambda t: 'No matches' in t, 'no-match')
        session.resize(44, 18)
        wait(lambda t: 'Clear' in t, 'compact-resize')
        session.send(b'\x1b')
        wait(lambda t: 'Clear' not in t, 'compact-cancel')
        session.resize(100, 24)
        session.send(b'\x06')
        wait(lambda t: 'Clear' in t, 'replacement-search-open')
        session.send(b'\x01\x7fneedle')
        wait(lambda t: 'FIRST' in t and count(1)(t), 'replacement-search-ready')
        session.send(b'\x0f')
        session.send(b'\x01' + str(second).encode('utf-8') + b'\r')
        wait(lambda t: 'SECOND SEARCH BOOK' in t and 'Clear' not in t and reading_mark(t) == (1, 0), 'book-replacement')
        session.send(b'\x06needle')
        wait(lambda t: 'No matches' in t and reading_mark(t) == (1, 0), 'new-source-no-stale-match')
        session.send(b'\x1b[21~')
        code = session.exit()
        require(code in (None, 0), 'Reader failed orderly exit')
        session.close()
        require(not session.forced, 'Reader required forced teardown')
        checks.append('orderly-exit')
    finally:
        if session:
            (evidence / 'session.vt').write_bytes(session.raw)
            (evidence / 'final.txt').write_text(text(), encoding='utf-8')
            session.close()
        (evidence / 'summary.json').write_text(json.dumps({'checks': checks, 'physical_pixels_verified': False, 'host_capabilities': synthetic_graphics_profile()}, indent=2) + '\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built Reader executable; only owned hidden instances are launched.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New private directory for original fixtures, VT, text and JSON; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Windows only: existing modern ConPTY runtime; default is the system runtime.')
    args = parser.parse_args()
    try:
        run(args)
    except Exception as error:
        print(error, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
