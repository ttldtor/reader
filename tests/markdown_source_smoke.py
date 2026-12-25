# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check Markdown representations and document identity through owned ConPTY/PTY.
Run: python tests/markdown_source_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Requires Python3 and a built Reader. --conpty-dll selects an existing Windows
runtime; default is the system runtime. --scenario defaults to all; basic checks
48/112 columns, light/dark, menu/Shift+F4, source colors and document info; large
checks a generated 2+ MiB Markdown file with a private 128 MiB Reader budget.
Writes only original fixtures, private state and VT/text/color/JSON evidence to
a new directory. Starts and closes only owned hidden processes. Never invokes
Copy path, so the user's clipboard is preserved. Transport captures do not
establish physical terminal pixel fidelity. Exit: 0 pass/help, 1 failure, 2 invalid
arguments. --help needs no executable and creates no files.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
import time

sys.dont_write_bytecode = True
from native_smoke import reading_mark, require, synthetic_graphics_profile
from reader_ui_smoke import Session, clickCaption, openBook
from markdown_layout_smoke import digest, peak_memory, style_at

TOGGLE = b'\x1b[1;2S'
DOCUMENT = '''# Source representation

VISIBLE_PROSE plain paragraph.

```cpp
if (enabled) return 42;
const char *name = "CPP_STRING";
// CPP_COMMENT
```

```python
def sample(): return 73
# PY_COMMENT
```

```sql
SELECT 91; -- SQL_COMMENT
```

'''


def token_style(screen, token):
    style_at(screen, token)  # Validate unique sample and foreground/background contrast.
    y, x = next((y, ''.join(row).index(token)) for y, row in enumerate(screen.grid) if token in ''.join(row))
    return screen.colors[y][x]


def ready(text, source):
    return ('[Source]' if source else '[Reading]') in text and 'Loading' not in text


def activate(session, caption, label):
    if 'Menu / Tab focus' not in session.text():
        session.send(b'\x1bOQ')
    session.wait(lambda t: 'Menu / Tab focus' in t, label)
    for _ in range(5):
        if caption in session.text():
            clickCaption(session, caption)
            return
        session.send(b'\x1b[6~')
        session.idle()
    raise AssertionError('Menu command unreachable: ' + caption)


def info(session, path, label):
    activate(session, 'Document info', label + '-menu')
    text = session.wait(lambda t: 'Path (' in t and 'Copy path' in t, label + '-dialog')
    require(path.name in text or path.suffix in text, 'Document info lost the file extension')
    # The field scrolls horizontally; capture both ends rather than requiring
    # the complete path to fit in a narrow terminal simultaneously.
    from document_heading_smoke import focus_field
    focus_field(session, 'Path (')
    session.send(b'\x1b[F')
    def path_end_visible(current):
        rows = current.splitlines()
        index = next((i for i, row in enumerate(rows) if 'Path (' in row), -1)
        return index >= 0 and index + 1 < len(rows) and path.name[-8:] in rows[index + 1]
    session.wait(path_end_visible, label + '-path-end')
    require('Copy path' in session.text(), 'Path navigation dismissed the info dialog')
    session.send(b'\x1b')
    session.wait(lambda t: 'Path (' not in t, label + '-close')


def basic(args, evidence, checks):
    book = evidence / 'long-filename-document-пример.md'
    book.write_bytes((DOCUMENT + ''.join(f'LOCATION_{i:03d} reading paragraph.\n\n' for i in range(90))).encode('utf-8'))
    plain = evidence / 'document.txt'
    plain.write_text('PLAIN_DOCUMENT_BODY\n', encoding='utf-8')
    fb2 = evidence / 'different-filename.fb2'
    fb2.write_text('''<?xml version="1.0" encoding="UTF-8"?>
<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">
<description><title-info><book-title>Metadata book title</book-title></title-info></description>
<body><section><p>BOOK_DOCUMENT_BODY</p></section></body></FictionBook>''', encoding='utf-8')
    for theme in ('light', 'dark'):
        with Session(args, evidence, 'basic-' + theme, book, columns=112, rows=36, theme=theme) as session:
            session.wait(lambda t: ready(t, False) and 'VISIBLE_PROSE' in t, 'reading')
            require(book.name in session.text().splitlines()[0], 'Heading does not show the Markdown filename')
            activate(session, 'View source', 'source-menu')
            session.wait(lambda t: ready(t, True) and '```cpp' in t and 'CPP_COMMENT' in t, 'source')
            session.send(b'\x1bOQ')
            session.wait(lambda t: ready(t, True) and 'Menu / Tab focus' not in t, 'source-quiet-reading')
            # Native syntax work is asynchronous; wait for its settled semantic colors.
            deadline = time.monotonic() + 15
            while True:
                session.idle()
                screen = session.capture('source-colors')
                if token_style(screen, 'return 42') != token_style(screen, 'CPP_COMMENT'):
                    break
                require(time.monotonic() < deadline, 'C++ fenced keyword/comment roles did not appear')
            require(token_style(screen, 'CPP_STRING') != token_style(screen, 'return 42'),
                    'C++ fenced string and keyword roles are identical')
            require(token_style(screen, 'def sample') != token_style(screen, 'PY_COMMENT'),
                    'Python fenced keyword/comment roles are identical')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, False) and '```cpp' not in t, 'reading-shortcut')
            session.send(b'\x1b[6~')
            before = session.wait(lambda t: ready(t, False) and reading_mark(t) not in (None, (1, 0)), 'reading-moved')
            mark = reading_mark(before)
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, True), 'source-corresponding-location')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, False) and reading_mark(t) == mark, 'exact-roundtrip')
            session.resize(48, 28)
            session.wait(lambda t: ready(t, False) and '.md' in t.splitlines()[0], 'narrow-reading-heading')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, True) and '.md' in t.splitlines()[0], 'narrow-source-heading')
            info(session, book, 'markdown-info')
            session.resize(112, 36)
            session.wait(lambda t: ready(t, True) and book.name in t.splitlines()[0], 'wide-source-restored')
            activate(session, 'Read Markdown', 'reading-menu')
            session.wait(lambda t: ready(t, False), 'reading-menu-restored')
            for path, token in ((plain, 'PLAIN_DOCUMENT_BODY'), (fb2, 'BOOK_DOCUMENT_BODY')):
                openBook(session, path, 'open-' + path.suffix[1:])
                session.wait(lambda t: token in t and path.name in t.splitlines()[0], 'identity-' + path.suffix[1:])
                if path == fb2:
                    require('Metadata book title' in session.text().splitlines()[0], 'Book metadata title was replaced')
                info(session, path, path.suffix[1:] + '-info')
            checks.extend(session.checks)


def large(args, evidence, checks, metrics):
    book = evidence / 'large.md'
    with book.open('w', encoding='utf-8', newline='') as output:
        output.write('# Large source\n\n')
        for index in range(18000):
            output.write(f'LARGE_{index:05d} ' + 'bounded content ' * 8 + '\n\n')
    with Session(args, evidence, 'large', book, columns=48, rows=28, theme='dark',
                 extra_args=('--memory-mib', '128')) as session:
        session.wait(lambda t: ready(t, False) and 'LARGE_00000' in t, 'large-reading')
        started = time.monotonic()
        session.send(TOGGLE)
        session.wait(lambda t: ready(t, True) and 'LARGE_00000' in t, 'large-source')
        metrics.append({'fixture_bytes': book.stat().st_size, 'source_switch_seconds': time.monotonic() - started,
                        'observed_process_peak_bytes': peak_memory(session.child), 'budget_mib': 128})
        session.send(b'\x1b[6~')
        session.wait(lambda t: ready(t, True) and re.search(r'byte [1-9][0-9]*', t), 'large-source-moved')
        session.send(TOGGLE)
        session.wait(lambda t: ready(t, False), 'large-reading-restored')
        checks.extend(session.checks)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built native Reader executable.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New evidence directory; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Existing Windows ConPTY DLL; default system runtime.')
    parser.add_argument('--scenario', choices=('all', 'basic', 'large'), default='all', help='Focused group; default all.')
    args = parser.parse_args()
    evidence = args.evidence_dir.resolve()
    manifest = {'passed': False, 'scenario': args.scenario, 'checks': [], 'large_metrics': [],
                'physical_pixels_verified': False, 'host_capabilities': synthetic_graphics_profile()}
    try:
        evidence.mkdir(parents=True, exist_ok=False)
        manifest['executable_sha256'] = digest(args.exe.resolve())
        if args.conpty_dll:
            manifest['conpty_dll_sha256'] = digest(args.conpty_dll.resolve())
        if args.scenario in ('all', 'basic'):
            basic(args, evidence, manifest['checks'])
        if args.scenario in ('all', 'large'):
            large(args, evidence, manifest['checks'], manifest['large_metrics'])
        manifest['passed'] = True
        print(f"Passed {len(manifest['checks'])} source-view observations.")
    except Exception as error:
        manifest['error'] = f'{type(error).__name__}: {error}'
        print(manifest['error'], file=sys.stderr)
        return 1
    finally:
        if evidence.is_dir() and 'executable_sha256' in manifest:
            (evidence / 'summary.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
