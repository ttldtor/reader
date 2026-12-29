# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check native Markdown graphics in owned hidden terminals.

Run: python tests/native_graphics_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY
Requires the native math, diagram and plot features and Python 3. --scenario selects all
(default), rendering, navigation, palette, fractions, prescripts, integrals or plots/sine/plot-math; --theme selects both palettes (default), dark
or light for rendering. Expanded checks roots, matrices and branching trees. Background also checks resolved AUTO; it uses the checked-in integral example.
Fractions, prescripts, integrals and plots check the checked-in examples.
Matrix pages the checked-in mixed complexity corpus at 112x40 and 32x24 in both themes.
Checks wide/narrow light/dark,
resize and source round trips. --conpty-dll selects an existing Windows runtime.
Writes original fixtures, VT, reconstructed cells, decoded actual SIXEL PNGs and
JSON only in the new evidence directory. Closes only owned hidden children.
No user books or clipboard access. Graphics capabilities and 10x20 cell metrics
are synthetic; decoded rasters do not prove physical terminal pixel fidelity.
Exit 0: pass/help; 1: failure; 2: invalid arguments. --help writes nothing.
"""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
import zlib

sys.dont_write_bytecode = True
from native_smoke import require, reading_mark, synthetic_graphics_profile
from reader_ui_smoke import Session
from markdown_source_smoke import TOGGLE, ready

DOCUMENT = "# Native graphics\n\nGRAPHICS_BEGIN\n\n~~~math\nE=mc^2\n~~~\n\n~~~mermaid\nflowchart LR\nA[Input] --> B[Process] --> C[Output]\n~~~\n\n~~~math\n\\unknown{x}\n~~~\n\nGRAPHICS_END\n"


def chunk(kind, data):
    return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)


def decode(payload):
    """Decode emitted RGB SIXEL without altering its geometry."""
    match = re.match(rb'"(\d+);(\d+);(\d+);(\d+)', payload)
    require(match is not None, 'Missing raster attributes')
    width, height = int(match[3]), int(match[4])
    require(0 < width <= 4096 and 0 < height <= 4096, 'Unbounded raster')
    pixels = bytearray(width * height * 4)
    palette = {}
    color = x = y = 0
    bounds = [width, height, 0, 0]
    index = match.end()
    while index < len(payload):
        char = payload[index]
        index += 1
        if char == 35:
            match = re.match(rb'(\d+)(?:;(\d+);(\d+);(\d+);(\d+))?', payload[index:])
            require(match is not None, 'Invalid palette')
            index += len(match[0])
            color = int(match[1])
            if match[2]:
                require(match[2] == b'2', 'Only RGB palettes supported')
                palette[color] = bytes([round(int(match[n]) * 255 / 100) for n in (3, 4, 5)] + [255])
        elif char == 36:
            x = 0
        elif char == 45:
            x = 0
            y += 6
        else:
            count = 1
            if char == 33:
                match = re.match(rb'(\d+)([?-~])', payload[index:])
                require(match is not None, 'Invalid repeat')
                count = int(match[1])
                char = match[2][0]
                index += len(match[0])
                require(count <= 4096, 'Unbounded repeat')
            if 63 <= char <= 126:
                value = char - 63
                for bit in range(6):
                    yy = y + bit
                    if value & (1 << bit) and yy < height:
                        left, right = max(0, x), min(width, x + count)
                        if right > left:
                            require(color in palette, 'Undefined color')
                            start = (yy * width + left) * 4
                            pixels[start:start + (right - left) * 4] = palette[color] * (right - left)
                            bounds = [min(bounds[0], left), min(bounds[1], yy),
                                      max(bounds[2], right), max(bounds[3], yy + 1)]
                x += count
            else:
                require(char in (10, 13), 'Unexpected SIXEL byte')
    scan = b''.join(b'\0' + pixels[y * width * 4:(y + 1) * width * 4] for y in range(height))
    png = (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0)) +
           chunk(b'IDAT', zlib.compress(scan, 9)) + chunk(b'IEND', b''))
    left, top, right, bottom = bounds
    require(right > left and bottom > top, 'Empty graphic content')
    content_width, content_height = right - left, bottom - top
    content_scan = b''.join(b'\0' + pixels[(y * width + left) * 4:(y * width + right) * 4]
                            for y in range(top, bottom))
    content_png = (b'\x89PNG\r\n\x1a\n' +
                   chunk(b'IHDR', struct.pack('>IIBBBBB', content_width, content_height, 8, 6, 0, 0, 0)) +
                   chunk(b'IDAT', zlib.compress(content_scan, 9)) + chunk(b'IEND', b''))
    transparent = sum(pixels[(y * width + x) * 4 + 3] == 0
                      for y in range(top, bottom) for x in range(left, right))
    return width, height, png, len(set(tuple(pixels[i:i + 4]) for i in range(0, len(pixels), 4))), bounds, content_png, transparent



def prose_marker(text, marker):
    """Match a complete reading phrase across horizontal spacing, retaining cell offsets.

    Keep rows, framing, punctuation and words intact: this observer does not join
    wrapped lines or normalize literal source/fallback content.
    """
    words = marker.split()
    if not words:
        return None
    pattern = r'(?<!\w)' + r'[ \t]+'.join(re.escape(word) for word in words) + r'(?!\w)'
    return re.search(pattern, text)


def capture_graphics(session, label, marker='GRAPHICS_BEGIN', *, since=0, minimum=2, background=None):
    raw = bytes(session.child.raw[since:])
    clears = list(re.finditer(rb'\x1b\[(?:2|3)J', raw))
    frame = raw[clears[-1].start():] if clears else raw
    matches = list(re.finditer(rb'\x1bP[0-9;]*q(.*?)\x1b\\', frame, re.S))
    require(len(matches) >= minimum, 'Visible graphics must emit complete SIXEL')
    screen = session.capture(label + '-colors')
    expected = background
    if expected is None:
        for row, cells in enumerate(screen.grid):
            line = ''.join(cells)
            if match := prose_marker(line, marker):
                color = screen.colors[row][match.start()][1]
                expected = [int(color[index:index + 2], 16) for index in (1, 3, 5)]
                break
        else:
            raise AssertionError('No normal-text background observation')
    else:
        color = screen.colors[2][2][1]
        observed = [int(color[index:index + 2], 16) for index in (1, 3, 5)]
        require(observed == expected, 'Page-cell background changed while scrolling')

    # Theme repaints replace images at the same location without necessarily
    # clearing the terminal. Compare the latest pixels at each location.
    latest = {}
    for match in matches:
        decoded = decode(match[1])
        latest[tuple(decoded[4])] = (match[1], decoded)

    result = []
    for payload, decoded in latest.values():
        width, height, png, colors, bounds, content_png, transparent = decoded
        require(colors > 1, 'Blank generated raster')
        require(bounds[2] <= screen.columns * 10 and bounds[3] <= screen.rows * 20,
                'Graphic paints outside the current synthetic viewport')
        require(transparent > 0, 'Native graphic paints an opaque background rectangle')
        definitions = re.findall(rb'#([0-9]+);2;([0-9]+);([0-9]+);([0-9]+)', payload)
        require(len(definitions) == 256, 'Incomplete stable palette')
        palette_sha = hashlib.sha256(repr(definitions).encode('ascii')).hexdigest()
        file = session.folder / (label + '-raster-' + str(len(result)) + '.png')
        file.write_bytes(png)
        content = file.with_stem(file.stem + '-content')
        content.write_bytes(content_png)
        result.append({'width': width, 'height': height, 'colors': colors,
                       'file': file.name, 'sha256_sixel': hashlib.sha256(payload).hexdigest(),
                       'content_box': bounds, 'content_width': bounds[2] - bounds[0],
                       'content_height': bounds[3] - bounds[1], 'content_file': content.name,
                       'background_policy': 'page cells through exact source color key',
                       'transparent_pixels_inside_content': transparent, 'cell_background_rgb': expected,
                       'palette_sha256': palette_sha})
    (session.folder / (label + '-rasters.json')).write_text(json.dumps(result, indent=2) + '\n')
    require(len(result) >= minimum, 'Visible graphics must remain distinct rasters')
    return result


def run(args, evidence, checks):
    book = evidence / 'native-graphics.md'
    book.write_text(DOCUMENT, encoding='utf-8')
    original = hashlib.sha256(book.read_bytes()).hexdigest()
    themes = ('dark', 'light') if args.theme == 'both' else (args.theme,)
    for theme in (() if args.scenario in ('navigation', 'palette') else themes):
        with Session(args, evidence, 'graphics-' + theme, book, columns=112, rows=40, theme=theme) as session:
            session.wait(lambda t: ready(t, False) and 'GRAPHICS_END' in t, 'wide-ready')
            require('E=mc^2' not in session.text() and 'A[Input]' not in session.text(), 'Supported fence stayed source')
            require('\\unknown{x}' in session.text(), 'Unsupported formula lost source fallback')
            wide = capture_graphics(session, 'wide')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, True) and 'E=mc^2' in t and 'A[Input]' in t and 'C[Output]' in t, 'source')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, False) and 'GRAPHICS_END' in t, 'back-to-reading')
            session.resize(32, 40)
            session.wait(lambda t: 'Loading' not in t and 'GRAPHICS_END' in t, 'narrow-ready')
            narrow = capture_graphics(session, 'narrow')
            require(all(row['content_width'] <= 300 for row in narrow[-2:]), 'Narrow graphics exceed column')
            require(any(row['content_height'] > row['content_width'] for row in narrow), 'Narrow chain did not stack')
            session.resize(112, 40)
            session.wait(lambda t: ready(t, False) and 'GRAPHICS_END' in t, 'wide-restored')
            capture_graphics(session, 'restored')
            checks.append({'theme': theme, 'checks': session.checks, 'wide': wide, 'narrow': narrow})
    require(hashlib.sha256(book.read_bytes()).hexdigest() == original, 'Source mutated')

    if args.scenario == 'rendering':
        return
    final = evidence / 'nav.md'
    state = evidence / 'navigation-state'
    state.mkdir()
    final.write_text('START_NAV\n\n' + ''.join('BODY_' + str(i).zfill(3) +
                     ' ordinary canonical text.\n\n' for i in range(30)) +
                     '~~~mermaid\nflowchart LR\nA[Input] --> B[Process] --> C[Output]\n~~~\n', encoding='utf-8')
    # At this width the final vertical chain is taller than the viewport, so End
    # must leave the first visible row inside the graphic, at a nonzero fraction.
    with Session(args, evidence, 'final-graphic-navigation', final, columns=32, rows=12,
                 theme='dark', state=state) as session:
        text = session.wait(lambda t: 'Loading' not in t and 'START_NAV' in t, 'navigation-start')
        match = re.search(r'block\s+\d+/(\d+)', text)
        require(match is not None, 'Missing canonical block count')
        last = int(match[1])
        before = len(session.child.raw)
        session.send(b'\x1b[F')
        session.wait(lambda t: 'Loading' not in t and reading_mark(t) is not None and
                     reading_mark(t)[0] == last and 'image ' in t, 'end-to-final-graphic')
        require(b'\x1bP' in bytes(session.child.raw[before:]), 'End did not emit the final graphic')
        mark = reading_mark(session.text())
        require(mark[1] > 0, 'Final chain must exercise a nonzero image fraction')
        session.send(TOGGLE)
        session.wait(lambda t: 'Loading' not in t and 'Input' in t and 'Output' in t, 'final-graphic-source')
        session.send(TOGGLE)
        session.wait(lambda t: 'Loading' not in t and 'image ' in t and reading_mark(t) == mark,
                     'final-graphic-roundtrip')
        session.send(b'\x1b[5~')
        session.wait(lambda t: 'Loading' not in t and reading_mark(t) is not None and
                     reading_mark(t)[0] < last and ('BODY_' in t or 'text.' in t),
                     'backfill-from-final-graphic')
        session.send(b'\x1b[F')
        session.wait(lambda t: 'Loading' not in t and 'image ' in t and reading_mark(t) == mark, 'save-graphic-mark')
        checks.append({'case': 'final-graphic-navigation', 'checks': session.checks})
    require(any('generated_image_fraction=' in file.read_text(encoding='utf-8')
                for file in state.rglob('*.xml')), 'Explicit graphic mark was not saved')
    with Session(args, evidence, 'graphic-restart', final, columns=32, rows=12,
                 theme='dark', state=state) as session:
        session.wait(lambda t: 'Loading' not in t and 'image ' in t and reading_mark(t) == mark,
                     'restart-preserves-graphic-fraction')
        checks.append({'case': 'graphic-restart', 'checks': session.checks})



def at_sample_boundary(text, tokens, *, end):
    """Observe sample navigation before issuing the next fixture input."""
    if not ready(text, False) or not all(prose_marker(text, token) for token in tokens):
        return False
    blocks = re.search(r'\bblock\s+(\d+)/(\d+)', text)
    mark = reading_mark(text)
    if blocks is None or mark is None:
        return False
    return mark[0] == int(blocks[2]) if end else mark == (1, 0)


def run_math_sample(args, evidence, checks, case):
    expected_rasters = 2 if case in ('plots', 'sine', 'expressions') else 3
    if case == 'fractions':
        filename, prefix = 'math-fractions.md', 'fraction'
        marker, ready_marker = 'The first step', 'Fractions can also'
        source_marker, fallback = r'\frac{\pi}{2}', r'\unknown{x}'
        end_tokens = ('layout.', 'Both')
    elif case == 'prescripts':
        filename, prefix = 'math-prescripts.md', 'prescript'
        marker, ready_marker = 'Each corner', 'Empty left indices'
        source_marker, fallback = r'\prescript{a}{b}{X}', r'\unknown{x}'
        end_tokens = ('four-corner', 'example.')
    elif case == 'integrals':
        filename, prefix = 'math-integrals.md', 'integral'
        marker, ready_marker = 'The area under', 'A finite interval'
        source_marker, fallback = r'\int_{-\infty}', r'\unknown{x}'
        end_tokens = ('integral', 'example.')
    elif case == 'expressions':
        filename, prefix = 'plot-expressions.md', 'expression'
        marker, ready_marker = 'Expression family', 'A pole'
        source_marker, fallback = 'x = -2,2', 'y=unknown(x)'
        end_tokens = ('expression', 'example.')
    elif case == 'sine':
        filename, prefix = 'sine-plot.md', 'sine'
        marker, ready_marker = 'The sine', 'Both signs'
        source_marker, fallback = 'x = -6,6', 'y=unknown(x)'
        end_tokens = ('sine', 'example.')
    else:
        filename, prefix = 'integral-area.md', 'plot'
        marker, ready_marker = 'The curve', 'Visible window'
        source_marker, fallback = 'x = -6,6', 'y=unknown(x)'
        end_tokens = ('shaded-area', 'example.')
    sample = Path(__file__).resolve().parents[1] / 'samples' / filename
    book = evidence / sample.name
    book.write_bytes(sample.read_bytes())
    original = hashlib.sha256(book.read_bytes()).hexdigest()
    themes = ('dark', 'light') if args.theme == 'both' else (args.theme,)
    for theme in themes:
        with Session(args, evidence, case + '-' + theme, book, columns=112, rows=40, theme=theme) as session:
            session.wait(lambda t: ready(t, False) and prose_marker(t, ready_marker), prefix + '-wide-ready')
            require(source_marker not in session.text(), 'Supported formula stayed source')
            require(fallback in session.text(), 'Unsupported formula lost source fallback')
            wide = capture_graphics(session, prefix + '-wide', marker)
            require(len(wide) == expected_rasters, 'All supported sample graphics must render')
            session.resize(32, 40)
            session.wait(lambda t: ready(t, False) and prose_marker(t, ready_marker), prefix + '-narrow-ready')
            narrow = capture_graphics(session, prefix + '-narrow', marker)
            require(len(narrow) == expected_rasters, 'Narrow sample lost a graphic')
            require(all(row['content_width'] <= 300 for row in narrow), 'Formula exceeds narrow column')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, True) and source_marker in t, prefix + '-source')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, False) and prose_marker(t, ready_marker), prefix + '-reading')
            session.send(b'\x1b[F')
            session.wait(lambda t: at_sample_boundary(t, end_tokens, end=True), prefix + '-end')
            session.send(b'\x1b[H')
            session.wait(lambda t: at_sample_boundary(t, (marker,), end=False), prefix + '-home')
            session.resize(112, 40)
            session.wait(lambda t: ready(t, False) and prose_marker(t, ready_marker), prefix + '-wide-restored')
            capture_graphics(session, prefix + '-restored', marker)
            checks.append({'case': case, 'theme': theme, 'checks': session.checks, 'wide': wide, 'narrow': narrow})
    require(hashlib.sha256(book.read_bytes()).hexdigest() == original, 'Math source mutated')


def run_background(args, evidence, checks):
    """Exercise the checked-in integral sample while its graphics cross viewport edges."""
    book = evidence / 'integral-area.md'
    book.write_bytes((Path(__file__).resolve().parents[1] / 'samples/integral-area.md').read_bytes())
    replies = {10: b'\x1b]10;rgb:d8/de/e9\x07', 11: b'\x1b]11;rgb:28/2c/34\x07'}
    themes = ('dark', 'light', 'auto') if args.theme == 'both' else (args.theme,)
    for theme in themes:
        with Session(args, evidence, 'background-' + theme, book, columns=112, rows=40,
                     theme=theme, default_colors=replies) as session:
            session.wait(lambda t: ready(t, False) and prose_marker(t, 'The curve'), 'background-wide-ready')
            baseline = capture_graphics(session, 'background-wide', 'The curve')
            background = baseline[0]['cell_background_rgb']

            def fresh_graphic(offset):
                return re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw[offset:]), re.S) is not None

            offset = len(session.child.raw)
            session.resize(32, 24)
            session.wait(lambda t: ready(t, False) and fresh_graphic(offset), 'background-narrow-ready')
            capture_graphics(session, 'background-narrow', since=offset, minimum=1, background=background)
            for step in range(3):
                before = reading_mark(session.text())
                offset = len(session.child.raw)
                session.send(b'\x1b[B')
                session.wait(lambda t: ready(t, False) and reading_mark(t) is not None and reading_mark(t) != before and fresh_graphic(offset),
                             'background-down-' + str(step))
                capture_graphics(session, 'background-scrolled-' + str(step), since=offset, minimum=1,
                                 background=background)
            offset = len(session.child.raw)
            session.send(b'\x1b[H')
            session.wait(lambda t: at_sample_boundary(t, ('The curve',), end=False) and fresh_graphic(offset),
                         'background-home')
            capture_graphics(session, 'background-home', since=offset, minimum=1, background=background)
            offset = len(session.child.raw)
            session.resize(112, 40)
            session.wait(lambda t: ready(t, False) and prose_marker(t, 'The curve') and fresh_graphic(offset),
                         'background-wide-restored')
            capture_graphics(session, 'background-restored', since=offset, background=background)
            checks.append({'case': 'background', 'theme': theme, 'checks': session.checks,
                           'cell_background_rgb': background})


def matrix_case_ids(text):
    """Read complete fixture annotations independently of LF/CRLF transport."""
    return {match[1] for line in text.splitlines()
            if (match := re.fullmatch(r'CASE ([A-Z]+-[0-9]+)', line))}


def matrix_cases(text):
    """Parse one complete fenced source per annotated case, independent of newlines."""
    pattern = re.compile(r'^CASE ([A-Z]+-[0-9]+)\s*\n\s*~~~(math|mermaid|plot)\s*\n(.*?)^~~~\s*$', re.M | re.S)
    cases = [(m.group(1), m.group(2), m.group(3).rstrip('\n')) for m in pattern.finditer(text.replace('\r\n', '\n'))]
    ids = [case[0] for case in cases]
    require(len(ids) == len(set(ids)) and set(ids) == matrix_case_ids(text), 'Malformed or duplicate matrix case')
    for case_id, language, source in cases:
        kind = case_id.split('-', 1)[0]
        require(kind == 'SOURCE' or {'MATH': 'math', 'DIAGRAM': 'mermaid', 'PLOT': 'plot'}.get(kind) == language,
                'Mismatched matrix language for ' + case_id)
        require(source.strip(), 'Empty matrix source')
    return cases


def run_matrix_case(args, evidence, theme, case, columns=112, navigation=False):
    case_id, language, source = case
    marker = 'CASE_START_' + case_id
    end = 'CASE_END_' + case_id
    case_name = 'matrix-' + theme + '-' + case_id + '-' + str(columns)
    book = evidence / (case_name + '.md')
    tail = ''.join('AFTER_ROW_' + str(i) + ' plain text.\n\n' for i in range(40)) if navigation else ''
    book.write_text(marker + '\n\n~~~' + language + '\n' + source + '\n~~~\n\n' + end + '\n\n' + tail, encoding='utf-8')
    with Session(args, evidence, case_name, book, columns=columns, rows=40, theme=theme) as session:
        session.wait(lambda t: ready(t, False) and marker in t and end in t, 'case-ready')
        if case_id.startswith('SOURCE-'):
            for line in source.splitlines():
                require(line.strip() in session.text(), case_id + ' lost source line ' + line)
            require(not re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw), re.S),
                    case_id + ' unexpectedly rendered')
            session.capture('source-fallback')
            return {'id': case_id, 'language': language, 'result': 'source'}
        session.wait(lambda t: re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw), re.S), 'case-sixel')
        rasters = capture_graphics(session, 'case-rendered', marker=marker, minimum=1)
        require(len(rasters) == 1, case_id + ' did not render exactly one graphic')
        navigation_rasters = []
        if navigation:
            background = rasters[0]['cell_background_rgb']
            before = reading_mark(session.text())
            offset = len(session.child.raw)
            session.send(b'\x1b[B')
            session.wait(lambda t: ready(t, False) and reading_mark(t) is not None and reading_mark(t) != before and end in t and
                                  re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw[offset:]), re.S), 'case-scroll')
            navigation_rasters.extend(capture_graphics(session, 'case-scroll', since=offset, background=background, minimum=1))
            offset = len(session.child.raw)
            session.send(b'\x1b[F')
            session.wait(lambda t: ready(t, False) and 'AFTER_ROW_39' in t, 'case-after-graphic')
            require(not re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw[offset:]), re.S),
                    case_id + ' emitted a new graphic in the text-only tail')
            offset = len(session.child.raw)
            session.send(b'\x1b[H')
            session.wait(lambda t: ready(t, False) and marker in t and end in t and
                                  re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw[offset:]), re.S), 'case-returned')
            navigation_rasters.extend(capture_graphics(session, 'case-returned', since=offset, background=background, minimum=1))
        return {'id': case_id, 'language': language, 'result': 'rendered', 'raster': rasters[0],
                'navigation_rasters': navigation_rasters}


def run_matrix(args, evidence, checks, fixture_name='complexity.md'):
    """Exercise a mixed corpus; component tests own the numerical/layout oracles."""
    fixture = Path(__file__).parent / 'fixtures/native-graphics' / fixture_name
    book = evidence / fixture_name
    original = fixture.read_bytes()
    book.write_bytes(original)
    expected = matrix_case_ids(original.decode('utf-8'))
    require(expected, 'Mixed corpus has no complete case annotations')
    cases = matrix_cases(original.decode('utf-8'))
    themes = ('dark', 'light') if args.theme == 'both' else (args.theme,)
    for theme in themes:
        widths = (80, 32) if fixture_name == 'expanded.md' else (112,)
        case_results = [dict(run_matrix_case(args, evidence, theme, case, width, navigation=fixture_name == 'expanded.md'), columns=width)
                        for case in cases for width in widths]
        with Session(args, evidence, fixture.stem + '-' + theme, book, columns=112, rows=40, theme=theme) as session:
            session.wait(lambda t: ready(t, False) and 'MATRIX_TOP' in t and
                                  re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw), re.S), 'matrix-wide')
            wide = capture_graphics(session, 'matrix-wide', marker='MATRIX_TOP', minimum=1)
            narrow_offset = len(session.child.raw)
            session.resize(32, 24)
            session.wait(lambda t: ready(t, False) and 'MATRIX_TOP' in t and
                                  re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw[narrow_offset:]), re.S), 'matrix-narrow')
            narrow = capture_graphics(session, 'matrix-narrow', marker='MATRIX_TOP', minimum=1)
            seen = set()
            page_rasters = []
            page_offset = narrow_offset
            for page in range(64):
                text = session.text()
                seen.update(re.findall(r'CASE ([A-Z]+-[0-9]+)', text))
                session.capture('matrix-page-' + str(page))
                if fixture_name == 'expanded.md' and re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw[page_offset:]), re.S):
                    page_rasters.append(capture_graphics(session, 'expanded-page-' + str(page),
                                                         since=page_offset, background=wide[0]['cell_background_rgb'], minimum=1))
                if 'MATRIX_BOTTOM' in text:
                    break
                before = reading_mark(text)
                require(before is not None, 'Mixed corpus lost canonical position')
                page_offset = len(session.child.raw)
                session.send(b'\x1b[6~')
                session.wait(lambda t: ready(t, False) and reading_mark(t) is not None and
                                      (reading_mark(t) != before or 'MATRIX_BOTTOM' in t),
                             'matrix-page-ready-' + str(page))
            else:
                raise AssertionError('Mixed corpus did not reach the footer within 64 pages')
            require(seen == expected, 'Mixed corpus case mismatch: missing=' + repr(expected - seen) + ' extra=' + repr(seen - expected))
            require('unknown' in session.text(), 'Unsupported tail did not retain readable source')
            session.send(b'\x1b[H')
            session.wait(lambda t: ready(t, False) and reading_mark(t) == (1, 0) and 'MATRIX_TOP' in t, 'matrix-home')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, True) and 'MATRIX_TOP' in t, 'matrix-source')
            session.send(TOGGLE)
            session.wait(lambda t: ready(t, False) and 'MATRIX_TOP' in t, 'matrix-reading')
            restore_offset = len(session.child.raw)
            session.resize(112, 40)
            session.wait(lambda t: ready(t, False) and 'MATRIX_TOP' in t and
                                  re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw[restore_offset:]), re.S), 'matrix-restored')
            restored = capture_graphics(session, 'matrix-restored', since=restore_offset, background=wide[0]['cell_background_rgb'], minimum=1)
            checks.append({'case': 'matrix', 'theme': theme, 'seen_cases': sorted(seen),
                           'pages': page + 1, 'wide': wide, 'narrow': narrow, 'restored': restored, 'page_rasters': page_rasters, 'case_results': case_results, 'checks': session.checks})
    require(book.read_bytes() == original and fixture.read_bytes() == original, 'Mixed corpus source changed')


def centered_boxes(width, height, pixels, tolerance=2):
    """Identify complete rectangular outlines and compare interior ink centres."""
    def on(x, y):
        return pixels[(y * width + x) * 4 + 3] != 0
    runs = []
    for y in range(height):
        start = None
        for x in range(width + 1):
            filled = x < width and on(x, y)
            if filled and start is None:
                start = x
            elif not filled and start is not None:
                if x - start >= 20:
                    runs.append((y, start, x - 1))
                start = None
    boxes = []
    for i, (top, left, right) in enumerate(runs):
        for bottom, l2, r2 in runs[i + 1:]:
            if bottom - top < 15 or abs(left - l2) > 1 or abs(right - r2) > 1:
                continue
            if all(on(left, y) and on(right, y) for y in range(top + 1, bottom)):
                boxes.append((left, top, right, bottom))
                break
    require(len(boxes) == 3, 'Expected three complete diagram node outlines')
    for left, top, right, bottom in boxes:
        # Ignore the border-adjacent pixels where connector strokes may overlap.
        # Node padding keeps label ink outside this two-pixel guard band.
        ink = [(x, y) for y in range(top + 3, bottom - 2)
               for x in range(left + 3, right - 2) if on(x, y)]
        require(ink, 'Diagram node has no visible label')
        xs, ys = zip(*ink)
        require(abs((min(xs) + max(xs)) / 2 - (left + right) / 2) <= tolerance,
                'Diagram label is not horizontally centered')
        require(abs((min(ys) + max(ys)) / 2 - (top + bottom) / 2) <= tolerance,
                'Diagram label is not vertically centered')
    return boxes


def run_diagram_centering(args, evidence, checks):
    from virtual_terminal_pixels import png
    fixture = Path(__file__).parent / 'fixtures/native-graphics/centering.md'
    original = fixture.read_bytes()
    book = evidence / 'centering.md'
    book.write_bytes(original)
    for theme in (('dark', 'light') if args.theme == 'both' else (args.theme,)):
        for face in ('serif', 'sans', 'mono'):
            state = evidence / ('center-state-' + theme + '-' + face)
            state.mkdir()
            (state / 'view-options.xml').write_text('<document-view version="3" source-line-numbers="false" reading-focus-marker="false" reading-width="full-width" source-width="full-width" formula-font="serif" label-font="' + face + '"/>', encoding='utf-8')
            with Session(args, evidence, 'center-' + theme + '-' + face, book, columns=112, rows=40, theme=theme, state=state) as session:
                session.wait(lambda t: ready(t, False) and 'CENTER_END' in t, 'center-wide')
                def check_frame(label, offset):
                    session.wait(lambda t: re.search(rb'\x1bP[0-9;]*q.*?\x1b\\', bytes(session.child.raw[offset:]), re.S), label + '-sixel')
                    captures = capture_graphics(session, label, marker='CENTER_BEGIN', since=offset, minimum=1)
                    require(len(captures) == 1, 'Expected one diagram raster')
                    w, h, rgba = png((session.folder / captures[0]['file']).read_bytes())
                    return centered_boxes(w, h, rgba)
                wide = check_frame('center-wide', 0)
                offset = len(session.child.raw)
                session.resize(32, 40)
                session.wait(lambda t: ready(t, False) and 'CENTER_END' in t, 'center-narrow')
                narrow = check_frame('center-narrow', offset)
                initial = reading_mark(session.text())
                require(initial is not None, 'Initial reading position missing')
                session.send(b'\x1b[F')
                session.wait(lambda t: 'SCROLL_BOTTOM' in t and reading_mark(t) != initial, 'center-end')
                offset = len(session.child.raw)
                session.send(b'\x1b[H')
                session.wait(lambda t: 'CENTER_BEGIN' in t and reading_mark(t) == initial, 'center-home')
                restored_narrow = check_frame('center-home-narrow', offset)
                session.send(TOGGLE)
                session.wait(lambda t: ready(t, True) and 'Wide caption' in t, 'center-source')
                session.send(TOGGLE)
                session.wait(lambda t: ready(t, False) and 'CENTER_END' in t, 'center-reading')
                session.resize(112, 40)
                session.wait(lambda t: ready(t, False) and 'CENTER_END' in t, 'center-restored')
                checks.append({'case': 'diagram-centering', 'theme': theme, 'face': face, 'wide_boxes': wide, 'narrow_boxes': narrow, 'home_boxes': restored_narrow})
    require(book.read_bytes() == original, 'Centering fixture changed')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Reader with native math, diagram and plot features.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New directory for owned captures.')
    parser.add_argument('--conpty-dll', type=Path, help='Optional existing Windows ConPTY runtime.')
    parser.add_argument('--scenario', choices=('all', 'rendering', 'navigation', 'palette', 'fractions', 'prescripts', 'integrals', 'plots', 'sine', 'expressions', 'plot-math', 'background', 'matrix', 'expanded', 'diagram-centering'), default='all',
                        help='Check both paths (default), rendered output, graphic navigation, stable palette/theme switching or fraction/index/prescript/integral/plot samples; plot-math selects plot examples; background checks scroll/resize and exact transparent backgrounds; matrix pages the existing complexity corpus; expanded checks roots, matrices and trees at 80/32 columns in both themes.')
    parser.add_argument('--theme', choices=('both', 'dark', 'light'), default='both',
                        help='Palettes for the rendering scenario; default both.')
    args = parser.parse_args()
    args.evidence_dir.mkdir(parents=True, exist_ok=False)
    executable_sha256 = hashlib.sha256(args.exe.read_bytes()).hexdigest()
    checks = []
    result = {'host_capabilities': synthetic_graphics_profile(), 'physical_pixels_verified': False, 'checks': checks}
    try:
        if args.scenario in ('all', 'diagram-centering'):
            run_diagram_centering(args, args.evidence_dir, checks)
        if args.scenario in ('all', 'matrix'):
            run_matrix(args, args.evidence_dir, checks)
        if args.scenario in ('all', 'expanded'):
            run_matrix(args, args.evidence_dir, checks, 'expanded.md')
        if args.scenario in ('all', 'background'):
            run_background(args, args.evidence_dir, checks)
        for case in ('fractions', 'prescripts', 'integrals', 'plots', 'sine', 'expressions'):
            if args.scenario in ('all', case) or (args.scenario == 'plot-math' and case in ('plots', 'sine', 'expressions')):
                run_math_sample(args, args.evidence_dir, checks, case)
        if args.scenario not in ('fractions', 'prescripts', 'integrals', 'plots', 'sine', 'expressions', 'plot-math', 'background', 'matrix', 'expanded', 'diagram-centering'):
            run(args, args.evidence_dir, checks)
        if args.scenario in ('all', 'palette'):
            palette_book = args.evidence_dir / 'palette.md'
            palette_book.write_text(DOCUMENT, encoding='utf-8')
            replies = {10: b'\x1b]10;rgb:20/20/20\x07', 11: b'\x1b]11;rgb:f4f4/f4f4/f4f4\x07'}
            with Session(args, args.evidence_dir, 'theme-palette', palette_book, columns=112, rows=40,
                         theme='auto', default_colors=replies) as session:
                session.wait(lambda t: ready(t, False) and 'GRAPHICS_END' in t, 'palette-auto')
                baseline = capture_graphics(session, 'auto')
                stable_palette = baseline[0]['palette_sha256']
                for mode in ('light', 'paper', 'dark', 'midnight', 'auto'):
                    session.send(b'\x1b[24~')
                    session.wait(lambda t, mode=mode: 'Theme: ' + mode in t, 'palette-' + mode)
                    current = capture_graphics(session, mode)
                    require(all(row['palette_sha256'] == stable_palette for row in current),
                            'Theme switch reassigned palette registers')
                checks.append({'case': 'theme-palette', 'checks': session.checks})

        require(hashlib.sha256(args.exe.read_bytes()).hexdigest() == executable_sha256, 'Executable changed during capture')
        for folder in sorted(args.evidence_dir.glob('background-*')):
            identity = {
                'schema_version': 1, 'executable_sha256': executable_sha256,
                'source_commit': os.environ.get('READER_SOURCE_COMMIT'),
                'session_sha256': hashlib.sha256((folder / 'session.vt').read_bytes()).hexdigest(),
                'input_trace_sha256': hashlib.sha256((folder / 'input-trace.jsonl').read_bytes()).hexdigest(),
            }
            (folder / 'capture-identity.json').write_text(json.dumps(identity, indent=2) + '\n')
        result['passed'] = True
    except Exception as error:
        result.update(passed=False, error=str(error))
    (args.evidence_dir / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
