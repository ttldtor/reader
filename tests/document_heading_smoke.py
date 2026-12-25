# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check narrow document headings and complete identity through owned ConPTY/PTY.
Run: python tests/document_heading_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR.
Requires Python 3 and an existing Reader; never builds. Checks light/dark at
48/112 columns, title/extension, Unicode, filename fallback, Markdown modes,
resize and read-only filename/path scrolling. --conpty-dll selects an existing
Windows runtime (default system). Writes original fixtures and VT/JSON captures
only to a new evidence directory; closes owned children, preserves clipboard.
Captures reconstruct terminal cells, not physical pixels. Exit: 0 pass/help,
1 failure, 2 invalid arguments. --help requires no inputs and creates no files.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import sys
sys.dont_write_bytecode = True
from native_smoke import require
from reader_ui_smoke import Session, openBook, waitSettled
from markdown_source_smoke import activate, TOGGLE


def field_row(text, caption):
    rows = text.splitlines()
    index = next((i for i, row in enumerate(rows) if caption in row), -1)
    return rows[index + 1] if 0 <= index < len(rows) - 1 else ''


def focus_field(session, caption):
    rows = session.text().splitlines()
    y = next(i for i, row in enumerate(rows) if caption in row) + 1
    x = rows[y - 1].index(caption) + 2
    session.send(f'\x1b[<0;{x + 1};{y + 1}M\x1b[<0;{x + 1};{y + 1}m'.encode())


def inspect_identity(session, path):
    activate(session, 'Document info', 'info-menu')
    waitSettled(session, lambda t: 'File (' in t and 'Path (' in t and 'Copy path' in t, 'info-dialog')
    for caption, value, name in [('File (', path.name, 'file'), ('Path (', str(path.resolve()), 'path')]:
        focus_field(session, caption)
        session.send(b'\x1b[H')
        waitSettled(session, lambda t: value[:12] in field_row(t, caption), name + '-start')
        # Both ends remain available, and typing must not modify read-only fields.
        session.send(b'IGNORED\x1b[F')
        waitSettled(session, lambda t: value[-14:] in field_row(t, caption) and 'IGNORED' not in field_row(t, caption), name + '-end')
        session.send(b'\x1b[H')
        waitSettled(session, lambda t: value[:12] in field_row(t, caption) and 'IGNORED' not in field_row(t, caption), name + '-unchanged')
    session.send(b'\x1b')
    waitSettled(session, lambda t: 'Copy path' not in t, 'info-closed')
    if 'Menu / Tab focus' in session.text():
        session.send(b'\x1bOQ')
    waitSettled(session, lambda t: 'Menu / Tab focus' not in t and 'HEADING_BODY' in t, 'reading-restored')


def run(args, out):
    folder = out / ('original-fixture-directory-' * 2)
    folder.mkdir()
    book = folder / ('reader-opds-' + 'a1b2c3d4' * 8 + '.fb2')
    template = '''<?xml version="1.0" encoding="UTF-8"?><FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0"><description><title-info><book-title>{title}</book-title></title-info></description><body><section><p>HEADING_BODY Original book fixture.</p></section></body></FictionBook>'''
    book.write_text(template.format(title='The Lantern Library'), encoding='utf-8')
    unicode = folder / 'unicode-title.fb2'
    unicode.write_text(template.format(title='Лунная библиотека — 長い物語'), encoding='utf-8')
    plain = folder / 'ordinary-document.txt'
    plain.write_text('PLAIN_HEADING_BODY\n', encoding='utf-8')
    md = folder / 'notes.md'
    md.write_text('# Notes\n\nMARKDOWN_HEADING_BODY\n\n```cpp\nreturn 42;\n```\n', encoding='utf-8')
    narrow_md = folder / 'a-deliberately-long-markdown-document-name.md'
    narrow_md.write_bytes(md.read_bytes())
    checks = []
    for theme in ('dark', 'light'):
        with Session(args, out, theme, book, columns=48, rows=20, theme=theme) as s:
            waitSettled(s, lambda t: 'HEADING_BODY' in t, '01-narrow-book')
            heading = s.text().splitlines()[0]
            require('The Lantern Library' in heading and '.fb2' in heading and 'Menu' in heading,
                    'Narrow heading lost book title, extension or Menu: ' + heading)
            inspect_identity(s, book)
            offset = len(s.child.raw)
            s.resize(112, 28)
            waitSettled(s, lambda t: b'\x1b[?2026l' in bytes(s.child.raw[offset:]) and 'The Lantern Library' in t.splitlines()[0] and '.fb2' in t.splitlines()[0], '02-wide-book')
            offset = len(s.child.raw)
            s.resize(48, 20)
            waitSettled(s, lambda t: b'\x1b[?2026l' in bytes(s.child.raw[offset:]) and s.observe().columns == 48 and 'The Lantern Library' in t.splitlines()[0] and 'HEADING_BODY' in t, '03-narrow-restored')
            for path, token, identity in [(unicode, 'HEADING_BODY', 'Лунная библиотека'), (plain, 'PLAIN_HEADING_BODY', 'ordinary-document.txt'), (md, 'MARKDOWN_HEADING_BODY', 'notes.md')]:
                openBook(s, path, 'open-' + path.stem)
                waitSettled(s, lambda t: token in t and identity in t.splitlines()[0], 'identity-' + path.stem)
                heading = s.text().splitlines()[0]
                require('\ufffd' not in heading, 'Invalid Unicode clipping in heading')
                if path == unicode:
                    require(not any(c.isascii() and c.isalnum() for c in heading.split('.fb2')[0]),
                            'Stale narrow characters remain inside the Unicode title')
            require('[Reading]' in s.text().splitlines()[0], 'Missing Markdown reading mode')
            s.send(TOGGLE)
            waitSettled(s, lambda t: '[Source]' in t.splitlines()[0] and '```cpp' in t and 'notes.md' in t.splitlines()[0], '04-markdown-source')
            s.send(TOGGLE)
            waitSettled(s, lambda t: '[Reading]' in t.splitlines()[0] and 'MARKDOWN_HEADING_BODY' in t, '05-markdown-reading')
            openBook(s, narrow_md, 'open-long-markdown')
            waitSettled(s, lambda t: 'MARKDOWN_HEADING_BODY' in t and '[Reading]' in t.splitlines()[0], '06-long-markdown')
            offset = len(s.child.raw)
            s.resize(32, 20)
            waitSettled(s, lambda t: b'\x1b[?2026l' in bytes(s.child.raw[offset:]) and s.observe().columns == 32 and '.md' in t.splitlines()[0] and '[Reading]' in t.splitlines()[0] and 'Menu' in t.splitlines()[0], '07-smallest-reading')
            s.send(TOGGLE)
            waitSettled(s, lambda t: '.md' in t.splitlines()[0] and '[Source]' in t.splitlines()[0] and 'Menu' in t.splitlines()[0], '08-smallest-source')
            checks.extend([theme + '/' + c for c in s.checks])
    return checks


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', required=True, type=Path, help='Existing Reader executable; no builds.')
    parser.add_argument('--evidence-dir', required=True, type=Path, help='New evidence directory; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing Windows ConPTY runtime; default system.')
    args = parser.parse_args()
    result = {'passed': False, 'physical_pixels_verified': False}
    out = args.evidence_dir.resolve()
    out.mkdir(parents=True, exist_ok=False)
    try:
        result['executable_sha256'] = hashlib.sha256(args.exe.read_bytes()).hexdigest()
        result['checks'] = run(args, out)
        result['passed'] = True
        print(f'Passed {len(result["checks"])} heading observations.')
        return 0
    except Exception as error:
        result['error'] = f'{type(error).__name__}: {error}'
        print(result['error'], file=sys.stderr)
        return 1
    finally:
        (out / 'summary.json').write_text(json.dumps(result, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')


if __name__ == '__main__':
    raise SystemExit(main())
