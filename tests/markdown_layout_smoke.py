# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Focused Markdown layout checks through owned Windows ConPTY / Linux PTY.
Run: python tests/markdown_layout_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Requires Python3 and a built Reader. --conpty-dll optionally selects an existing
Windows runtime. Defaults: one-page, Standard keymap, 200-column text preference;
the actual viewport still constrains layout. Creates only original fixtures,
private settings and VT/text/color/JSON evidence. Starts/closes owned hidden
children; does not open a GUI, read user books or change user settings.
Checks narrow/wide layout, light/dark, two pages and deterministic large inputs.
--scenario selects a focused group; --large-case selects one large fixture.
Records load time and observed owned-process peak RSS; no invented memory ceiling.
Transport reconstruction does not establish physical terminal pixel fidelity.
Exit: 0 pass/help, 1 assertion/runtime/I/O failure, 2 invalid arguments.
--help requires no executable and writes no files.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import sys
import time

sys.dont_write_bytecode = True
from native_smoke import reading_mark, require, synthetic_graphics_profile
from reader_ui_smoke import Session
from two_page_smoke import choose_layout


TABLE = """# Editions and prices

Three editions of the same book:

| Edition | Price | Notes |
| :--- | ---: | :---: |
| Pocket | 9.50 | Ready |
| Illustrated collector edition | 125.00 | Two volumes and large pictures |
| EPUB | 2.00 | Download |

## Notes

The price belongs to its edition, even when a cell needs more than one line.
"""
BLOCKS = '''# Markdown containers

> - QUOTE_LIST

- > LIST_QUOTE

> OUTER voice continues over several terminal rows because the quotation is deliberately long.
>
> > INNER voice continues over several terminal rows and remains nested within the first quotation.

9. NINE keeps its hanging indent when this item wraps over several terminal rows.

   CONTINUATION belongs to item nine.
10. TEN follows the preceding loose item.

```cpp
if (ready) {
    open_book("a-deliberately-long-book-name-for-a-small-terminal-with-extra-characters.epub");

    return;
}
```

PROSE_AGAIN ends the code block.
'''

SPREAD_PREFIX = '''| Entry | Price |
| :--- | ---: |
| SPREAD_PRICE | 42.00 |
| SPREAD_OTHER | 7.00 |

> - SPREAD_QUOTE_LIST

- > SPREAD_LIST_QUOTE

```cpp
    spread_call("a-long-argument-that-must-wrap-in-one-reading-column-but-must-stay-out-of-the-gap-between-pages.epub");
    SPREAD_CODE_END();
```

'''
# BookStyle defaults to a three-cell first-line indent. These fixtures
# use reading columns wide enough to retain it at each checked size.
FIRST_LINE_CELLS = 3
SPREAD_GAP_CELLS = 2  # MixedDocumentViewConfig default retained by Reader.


def digest(path):
    value = hashlib.sha256()
    with path.open('rb') as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b''):
            value.update(chunk)
    return value.hexdigest()


def make_fixtures(evidence):
    folder = evidence / 'fixtures'
    folder.mkdir()
    values = {'tables': TABLE, 'blocks': BLOCKS,
              'spread': SPREAD_PREFIX + '\n\n'.join(f'PARA{i:03d} Original Markdown paragraph for two reading columns.'
                                     for i in range(100)) + '\n',
              'overflow': '| ' + ' | '.join(f'H{i:02d}' for i in range(24)) + ' |\n' +
                          '| ' + ' | '.join('---' for _ in range(24)) + ' |\n' +
                          '| ' + ' | '.join(f'V{i:02d}' for i in range(24)) + ' |\n'}
    for key, value in values.items():
        (folder / (key + '.md')).write_text(value, encoding='utf-8')
    many = folder / 'large-rows.md'
    with many.open('w', encoding='utf-8', newline='\n') as target:
        target.write('| Entry | Description |\n| :--- | ---: |\n')
        for index in range(14000):
            target.write(f'| ROW{index:05d} | ' + 'Original bounded table content. ' * 5 + '|\n')
    cell = folder / 'large-cell.md'
    cell.write_text('| Entry | Description |\n| :--- | ---: |\n| LARGE_CELL | ' +
                    ('cell-data ' * ((960 * 1024) // 10)) + 'END_CELL |\n', encoding='utf-8')
    code = folder / 'large-code.md'
    code.write_text('```text\nLARGE_CODE ' + 'code-data ' * ((960 * 1024) // 10) + 'END_CODE\n```\n', encoding='utf-8')
    return {path.stem: path for path in folder.glob('*.md')}


def peak_memory(child):
    """Read only the owned Reader handle/PID; do not enumerate unrelated processes."""
    if os.name == 'nt':
        from ctypes import wintypes

        class Counters(ctypes.Structure):
            _fields_ = [('cb', wintypes.DWORD), ('faults', wintypes.DWORD)] + [
                (name, ctypes.c_size_t) for name in ('peak', 'working', 'peak_paged', 'paged',
                                                   'peak_nonpaged', 'nonpaged', 'pagefile', 'peak_pagefile')]

        counters = Counters()
        counters.cb = ctypes.sizeof(counters)
        api = ctypes.WinDLL('psapi', use_last_error=True).GetProcessMemoryInfo
        api.argtypes = [wintypes.HANDLE, ctypes.POINTER(Counters), wintypes.DWORD]
        api.restype = wintypes.BOOL
        require(api(child.process.process, ctypes.byref(counters), counters.cb),
                'Cannot measure owned Reader peak working set')
        return {'peak_rss_bytes': counters.peak, 'source': 'GetProcessMemoryInfo.PeakWorkingSetSize'}
    status = Path('/proc') / str(child.process.pid) / 'status'
    if status.exists():
        match = re.search(r'^VmHWM:\s+(\d+) kB$', status.read_text(), re.MULTILINE)
        if match:
            return {'peak_rss_bytes': int(match[1]) * 1024, 'source': '/proc/owned-pid/status.VmHWM'}
    # getrusage(RUSAGE_CHILDREN) is a cumulative maximum of exited children and
    # cannot honestly measure this still-running child in isolation.
    return {'peak_rss_bytes': None, 'source': None, 'unavailable': 'No per-owned-child peak RSS interface'}


def line_with(text, token):
    lines = [line for line in text.splitlines() if token in line]
    require(len(lines) == 1, 'Expected one visible source token: ' + token)
    return lines[0]


def style_at(screen, token):
    matches = [(y, ''.join(row).index(token)) for y, row in enumerate(screen.grid) if token in ''.join(row)]
    require(len(matches) == 1, 'Expected unique style sample: ' + token)
    y, x = matches[0]
    foreground, background, _ = screen.colors[y][x]
    require(foreground != background, 'Source text and background colors are identical')
    return foreground, background


def separated_heading(text, title):
    lines = text.splitlines()
    matches = [(index, line) for index, line in enumerate(lines) if line.strip(' │>') == title]
    require(len(matches) == 1, 'Expected one standalone heading: ' + title)
    index, line = matches[0]
    require(index > 0 and not lines[index - 1].strip(' │>'), 'Heading is glued to preceding content: ' + title)
    require(index + 1 < len(lines) and not lines[index + 1].strip(' │>'),
            'Heading is glued to following content: ' + title)
    return line.index(title)


def check_blocks(text, narrow):
    lines = text.splitlines()
    for token in ('LIST_QUOTE', 'OUTER', 'INNER', 'NINE'):
        index = next(index for index, line in enumerate(lines) if token in line)
        require(index > 0 and not lines[index - 1].strip(' │>'),
                'Independent container/quote level is glued to preceding block: ' + token)
    title = next(index for index, line in enumerate(lines) if 'Markdown containers' in line)
    require(not lines[title + 1].strip(' │>'), 'Opening title is glued to its first container')
    quote_list = line_with(text, 'QUOTE_LIST')
    list_quote = line_with(text, 'LIST_QUOTE')
    list_quote_index = next(index for index, line in enumerate(lines) if 'LIST_QUOTE' in line)
    require(lines[list_quote_index - 1].index('│', 1) == quote_list.index('│', 1),
            'A new quote guide starts before its first item instead of finishing the preceding block')
    inner_index = next(index for index, line in enumerate(lines) if 'INNER' in line)
    inner_column = lines[inner_index].index('INNER')
    require(lines[inner_index - 1][:inner_column].count('│') == 2,
            'Nested quote guide starts above its content instead of preserving only the outer guide')
    require(quote_list.index('│', 1) < quote_list.index('-'), 'Outer quote was placed after the list marker')
    require(list_quote.index('-') < list_quote.index('│', list_quote.index('-')), 'Inner quote was placed before marker')
    nine = line_with(text, 'NINE')
    continuation = line_with(text, 'CONTINUATION')
    ten = line_with(text, 'TEN')
    require('9.' in nine and '10.' in ten, 'Ordered list numbering was lost')
    require(continuation.index('CONTINUATION') == nine.index('NINE'), 'Continuation lost hanging item indent')
    inner = line_with(text, 'INNER')
    require(inner[:inner.index('INNER')].count('│') >= 3, 'Nested quote gutter was lost')
    authored = line_with(text, 'open_book')
    require(authored[:authored.index('open_book')].endswith('    '), 'Authored code indentation was lost')
    if narrow:
        require('↪' in text, 'Soft code wrapping is indistinguishable from an authored new line')
    require('↪' not in line_with(text, 'PROSE_AGAIN'), 'Code continuation decoration leaked into prose')


def check_table(text, narrow):
    rows = text.splitlines()
    prose = next(i for i, row in enumerate(rows) if 'Three editions of the same book:' in row)
    header = next(i for i, row in enumerate(rows) if 'Edition' in row and 'Price' in row)
    require(header >= prose + 2, 'Table header touches the preceding prose')
    heading_column = separated_heading(text, 'Notes')
    body_column = line_with(text, 'The price belongs').index('The price belongs')
    margin = rows[header].index('Edition')
    require(heading_column == margin, 'Subheading is not aligned with the reading margin')
    require(body_column == margin + FIRST_LINE_CELLS, 'Body lost its first-line indent')
    require(line_with(text, 'Editions and prices').index('Editions and prices') > body_column,
            'Opening title lost its distinct centered placement')
    prices = [line_with(text, token) for token in ('9.50', '125.00', '2.00')]
    require(len({line.index(token) + len(token) for line, token in zip(prices, ('9.50', '125.00', '2.00'))}) == 1,
            'Right-aligned prices do not share a column edge')
    require('Edition | Price' not in text and 'Pocket |' not in text, 'Table was flattened into prose pipes')
    require('Ready' in text and 'Download' in text and 'EPUB' in text, 'Table lost cell values')
    if narrow:
        require('Illustrated collector edition' not in text, 'Long cell did not wrap in narrow table')
        require('collector' in text and 'edition' in text and 'pictures' in text, 'Wrapped cells lost content')


def small_layouts(args, evidence, books, observations):
    colors = {}
    for theme in ('dark', 'light'):
        for kind in (('blocks', 'tables') if args.scenario == 'all' else (args.scenario,)):
            with Session(args, evidence, kind + '-' + theme, books[kind], columns=80, rows=44,
                         theme=theme, extra_args=('--no-images', '--keymap', 'standard', '--columns', '200')) as session:
                for columns in (80, 48, 120):
                    if columns != 80:
                        session.resize(columns, 44)
                    token = 'PROSE_AGAIN' if kind == 'blocks' else 'EPUB'
                    text = session.wait(lambda t: token in t, f'layout-{columns}')
                    (check_blocks if kind == 'blocks' else check_table)(text, columns == 48)
                    if kind == 'tables':
                        sample = session.capture(f'header-style-{columns}')
                        require(style_at(sample, 'Price')[0] != style_at(sample, 'Pocket')[0],
                                'Table header must differ from body beyond font weight')
                        require(style_at(sample, 'Price')[1] == style_at(sample, 'Pocket')[1],
                                'Table header unexpectedly became a filled panel')

                    if columns == 48:
                        colors[kind, theme] = style_at(session.capture('theme-sample'), 'open_book' if kind == 'blocks' else 'Pocket')
                observations.extend(session.checks)
    for kind in (('blocks', 'tables') if args.scenario == 'all' else (args.scenario,)):
        require(colors[kind, 'dark'][1] != colors[kind, 'light'][1], 'Light/dark source backgrounds did not change')


def spread_positions(text):
    return sorted({match.start() for line in text.splitlines() for match in re.finditer(r'PARA\d{3}', line)})


def check_spread_blocks(screen):
    lines = [''.join(row) for row in screen.grid]
    text = '\n'.join(lines)
    positions = spread_positions(text)
    require(len(positions) == 2, 'Expected exactly two Markdown reading columns')
    left, right = (position - FIRST_LINE_CELLS for position in positions)
    require(line_with(text, 'SPREAD_PRICE').index('SPREAD_PRICE') == left,
            'First table cell does not start at the reading margin')
    gap_start = right - SPREAD_GAP_CELLS
    prefix_tokens = ('Price', 'SPREAD_PRICE', 'SPREAD_OTHER', 'SPREAD_QUOTE_LIST', 'SPREAD_LIST_QUOTE',
                     'spread_call', 'SPREAD_CODE_END')
    source_rows = []
    for token in prefix_tokens:
        row = line_with(text, token)
        column = row.index(token)
        require(left <= column < gap_start and column + len(token) <= gap_start,
                'Markdown prefix token escaped its reading column: ' + token)
        source_rows.append(next(index for index, value in enumerate(lines) if token in value))
    first, last = min(source_rows), max(source_rows)
    prose_background = style_at(screen, 'PARA000')[1]
    for y in range(first, last + 1):
        # Reader deliberately paints its existing one-cell ReadingDivider inside
        # this gutter; source text and code surfaces must still remain outside it.
        gutter = lines[y][gap_start:right]
        require(gutter.count('│') == 1 and set(gutter) <= {' ', '│'},
                'Markdown source text entered the structural two-page gutter')
        require(all(screen.colors[y][x][1] == prose_background for x in range(gap_start, right)),
                'Markdown block background entered the two-page column gap')
    require(any('↪' in lines[y][left:gap_start] for y in range(first, last + 1)),
            'Code was not soft-wrapped within its reading column')
    quote_list = line_with(text, 'SPREAD_QUOTE_LIST')[left:gap_start]
    list_quote = line_with(text, 'SPREAD_LIST_QUOTE')[left:gap_start]
    require(quote_list.index('│') < quote_list.index('-') and list_quote.index('-') < list_quote.index('│'),
            'Two-page rendering lost mixed quote/list container order')
    prices = [line_with(text, token)[:gap_start] for token in ('42.00', '7.00')]
    require(prices[0].index('42.00') + 5 == prices[1].index('7.00') + 4 ==
            line_with(text, 'Price').index('Price') + 5,
            'Two-page table prices lost their shared right edge')
    require('SPREAD_PRICE |' not in text, 'Two-page table was flattened into prose')


def two_pages(args, evidence, book, observations):
    for theme in ('dark', 'light'):
        state = evidence / ('state-spread-' + theme)
        with Session(args, evidence, 'spread-' + theme, book, columns=144, rows=36, theme=theme, state=state,
                     extra_args=('--no-images', '--keymap', 'standard', '--columns', '200')) as session:
            session.wait(lambda t: 'PARA000' in t and 'SPREAD_PRICE' in t, 'one-page-start')
            choose_layout(session, state, 'Two pages')
            text = session.wait(lambda t: len(spread_positions(t)) == 2 and 'SPREAD_CODE_END' in t,
                                'two-reading-columns')
            entries = sorted((m.start(), y, int(m[1])) for y, line in enumerate(text.splitlines())
                             for m in re.finditer(r'PARA(\d{3})', line))
            require([value for _, _, value in entries] == list(range(len(entries))),
                    'Markdown spread skipped/repeated a paragraph')
            check_spread_blocks(session.capture('two-page-blocks-and-gap'))
            anchor = reading_mark(session.text())
            require(anchor is not None, 'Two-page Markdown did not publish its source anchor')
            session.resize(48, 24)
            session.wait(lambda t: reading_mark(t) == anchor and 'SPREAD_PRICE' in t and
                         len(spread_positions(t)) <= 1, 'narrow-fallback-preserves-anchor')
            session.resize(144, 36)
            session.wait(lambda t: reading_mark(t) == anchor and len(spread_positions(t)) == 2 and
                         'SPREAD_CODE_END' in t, 'wide-spread-restores-anchor')
            check_spread_blocks(session.capture('restored-two-page-blocks-and-gap'))
            observations.extend(session.checks)


def visible_failure(text):
    return re.search(r'Document preparation\s+failed|Cannot open', text, re.IGNORECASE) is not None


def large_inputs(args, evidence, books, observations, metrics):
    for kind, token in [('large-rows', 'ROW00000'), ('large-cell', 'LARGE_CELL'), ('large-code', 'LARGE_CODE')]:
        if args.large_case not in ('all', kind):
            continue
        started = time.monotonic()
        record = {'fixture': kind, 'file_bytes': books[kind].stat().st_size, 'stage': 'starting', 'passed': False}
        metrics.append(record)
        try:
            with Session(args, evidence, kind, books[kind], columns=48, rows=24, theme='dark',
                         extra_args=('--no-images', '--keymap', 'standard', '--columns', '200')) as session:
                try:
                    record['stage'] = 'waiting-first-viewport'
                    session.child.wait(lambda t: token in t or visible_failure(t),
                                       'large-input-first-viewport', timeout=60)
                    record['first_wait_elapsed_seconds'] = time.monotonic() - started
                    session.child.settle()
                    require(token in session.text(), 'Large input failed before its first viewport: ' + session.text())
                    record['load_and_first_view_seconds'] = time.monotonic() - started
                    session.capture('large-input-first-viewport')
                    record['stage'] = 'waiting-next-page'
                    session.send(b'\x1b[6~')
                    session.child.wait(lambda t: visible_failure(t) or (token not in t and 'block ' in t),
                                       'large-input-next-page', timeout=60)
                    session.child.settle()
                    require(not visible_failure(session.text()), 'Large input failed during navigation: ' + session.text())
                    session.capture('large-input-next-page')
                    record['stage'] = 'view-checks-complete'
                except Exception as error:
                    record['error'] = f'{type(error).__name__}: {error}'
                    session.capture('large-input-failure')
                    raise
                finally:
                    record['elapsed_before_cleanup_seconds'] = time.monotonic() - started
                    try:
                        record.update(peak_memory(session.child))
                    except Exception as error:
                        record['memory_error'] = f'{type(error).__name__}: {error}'
                        if 'error' not in record:
                            raise
                    finally:
                        observations.extend(session.checks)
                record['stage'] = 'closing-owned-session'
            record['passed'] = True
            record['stage'] = 'complete'
        except Exception as error:
            record.setdefault('error', f'{type(error).__name__}: {error}')
            raise
        finally:
            record['session_wall_seconds'] = time.monotonic() - started


def overflow_range(text):
    match = re.search(r'columns (\d+)-(\d+)/(\d+)', text)
    return tuple(map(int, match.groups())) if match else None


def overflow(args, evidence, book, observations):
    with Session(args, evidence, 'table-overflow', book, columns=48, rows=24, theme='dark',
                 extra_args=('--no-images', '--keymap', 'standard', '--columns', '200')) as session:
        text = session.wait(lambda t: overflow_range(t) is not None and 'V00' in t,
                            'overflow-initial-range')
        initial = overflow_range(text)
        require(initial[0] == 1 and initial[1] < initial[2] == 24,
                'Narrow table did not disclose a bounded subset of all columns')
        require('V23' not in text, 'Overflow fixture did not hide the final column initially')
        session.send(b'\x1b[1;3C')  # Alt+Right; preserve ordinary reading navigation.
        text = session.wait(lambda t: (overflow_range(t) or (0, 0, 0))[0] == 2,
                            'overflow-advance-one-column')
        require(overflow_range(text)[2] == 24, 'Horizontal movement changed table column count')
        for step in range(20):
            if 'V23' in text:
                break
            before = overflow_range(text)[0]
            session.send(b'\x1b[1;3C')
            text = session.wait(lambda t: (overflow_range(t) or (0, 0, 0))[0] > before,
                                f'overflow-advance-{step + 2}')
        require('V23' in text, 'Final hidden table cell was unreachable with bounded horizontal navigation')
        for _ in range(20):
            if overflow_range(text)[0] == 1:
                break
            before = overflow_range(text)[0]
            session.send(b'\x1b[1;3D')
            text = session.wait(lambda t: (overflow_range(t) or (0, 0, 0))[0] == before - 1,
                                f'overflow-return-{before - 1}')
        require(overflow_range(text)[0] == 1 and 'V00' in text,
                'Alt+Left did not restore the initial table columns')
        session.resize(120, 24)
        text = session.wait(lambda t: overflow_range(t) is not None and overflow_range(t)[0] == 1 and
                            overflow_range(t)[1] > initial[1], 'overflow-wider-range')
        require(overflow_range(text)[2] == 24, 'Resize lost hidden table columns')
        session.resize(48, 24)
        text = session.wait(lambda t: overflow_range(t) == initial and 'V00' in t,
                            'overflow-narrow-restored-range')
        observations.extend(session.checks)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built native Reader executable.')
    parser.add_argument('--evidence-dir', type=Path, required=True,
                        help='New directory for generated original fixtures, private state and captured results; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Windows only: existing ConPTY DLL; default uses system runtime.')
    parser.add_argument('--scenario', choices=('all', 'blocks', 'tables', 'spread', 'overflow', 'large'), default='all',
                        help='Focused group to execute; default all. Summary identifies executed scope.')
    parser.add_argument('--large-case', choices=('all', 'large-rows', 'large-cell', 'large-code'), default='all',
                        help='Large fixture selection for --scenario large/all; default all.')
    args = parser.parse_args()
    manifest = {'passed': False, 'physical_pixels_verified': False, 'host_capabilities': synthetic_graphics_profile(),
                'checks': [], 'large_input_metrics': [], 'scenario': args.scenario, 'large_case': args.large_case}
    evidence = args.evidence_dir.resolve()
    try:
        evidence.mkdir(parents=True, exist_ok=False)
        manifest['executable_sha256'] = digest(args.exe.resolve())
        if args.conpty_dll:
            manifest['conpty_dll_sha256'] = digest(args.conpty_dll.resolve())
        books = make_fixtures(evidence)
        manifest['fixtures'] = {name: {'sha256': digest(path), 'bytes': path.stat().st_size} for name, path in books.items()}
        if args.scenario in ('all', 'blocks', 'tables'):
            small_layouts(args, evidence, books, manifest['checks'])
        if args.scenario in ('all', 'spread'):
            two_pages(args, evidence, books['spread'], manifest['checks'])
        if args.scenario in ('all', 'overflow'):
            overflow(args, evidence, books['overflow'], manifest['checks'])
        if args.scenario in ('all', 'large'):
            large_inputs(args, evidence, books, manifest['checks'], manifest['large_input_metrics'])
        manifest['passed'] = True
        print(f"Passed {len(manifest['checks'])} Markdown layout transport observations.")
    except Exception as error:
        manifest['error'] = f'{type(error).__name__}: {error}'
        print(manifest['error'], file=sys.stderr)
        return 1
    finally:
        if evidence.is_dir() and 'executable_sha256' in manifest:
            (evidence / 'summary.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
