# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check multi-hydroxyl benzene Markdown graphics through owned hidden Reader terminals.

Run: python tests/polyhydroxy_smoke.py --exe BUILD/reader.exe --evidence-dir NEW_DIRECTORY
Requires Reader built with native chemistry enabled and Python 3. --theme selects
both palettes (default), dark or light. --conpty-dll optionally selects an existing
Windows ConPTY runtime. Individual supported and unsupported examples are checked
at 80 and 32 columns. Dense supported structures that exceed the narrow viewport
remain readable source without scaling; the mixed fixture checks paging, Home, resize and source
round trips, plus the shipped sample at both sizes. Raw terminal output, input trace, cell colors, decoded SIXEL and JSON
are saved in a new directory. Only owned processes are started and closed. The
terminal's graphics capabilities and 10x20 cell metrics are synthetic; decoded
SIXEL and reconstructed cells do not establish physical-terminal pixel fidelity.
Exit 0: pass/help; 1: failure; 2: invalid arguments. --help creates no files.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True
from native_smoke import reading_mark, require, synthetic_graphics_profile
from native_graphics_smoke import capture_graphics
from markdown_source_smoke import TOGGLE, ready
from reader_ui_smoke import Session

SIXEL = re.compile(rb'\x1bP[0-9;]*q.*?\x1b\\', re.S)
FIXTURE = Path(__file__).parent / 'fixtures/native-graphics/polyhydroxy.md'
NARROW_VIEWPORT_FALLBACK = frozenset({'POLYOH-03', 'POLYOH-04', 'POLYOH-05'})


def cases(text):
    """Extract complete individually identified fixtures without interpreting syntax."""
    text = text.replace('\r\n', '\n')
    pattern = re.compile(r'^CASE ([A-Z]+-[0-9]+)\s*\n\s*~~~(math|chemfig)\s*\n([^\n]+)\n~~~\s*$', re.M)
    found = [(m[1], m[2], m[3]) for m in pattern.finditer(text)]
    ids = {match[1] for line in text.splitlines() if (match := re.fullmatch(r'CASE ([A-Z]+-[0-9]+)', line))}
    require(len(found) == len(ids) == 9 and {row[0] for row in found} == ids,
            'Fixture cases are missing, malformed or duplicated')
    require({row[0] for row in found} == {'POLYOH-01', 'POLYOH-02', 'POLYOH-03', 'POLYOH-04', 'POLYOH-05', 'POLYOH-06', 'SOURCE-01', 'SOURCE-02', 'SOURCE-03'},
            'Unexpected case identifiers')
    return found


def source_visible(text, source):
    """Find a source line across terminal wraps and an optional line-number gutter."""
    lines = (re.sub(r'^\s*\d+\s+', '', line.strip(' │┃|↪')) for line in text.splitlines())
    screen = re.sub(r'\s+', '', ''.join(lines))
    return re.sub(r'\s+', '', source) in screen


def one_case(args, evidence, theme, columns, case):
    case_id, language, source = case
    name = f'{theme}-{columns}-{case_id}'
    marker, end = 'CASE_START', 'CASE_END'
    book = evidence / (name + '.md')
    book.write_text(f'{marker}\n\n~~~{language}\n{source}\n~~~\n\n{end}\n', encoding='utf-8')
    with Session(args, evidence, name, book, columns=columns, rows=40, theme=theme) as session:
        session.wait(lambda t: ready(t, False) and marker in t and end in t, 'case-ready')
        unsupported = case_id.startswith('SOURCE-')
        viewport_limit = columns == 32 and case_id in NARROW_VIEWPORT_FALLBACK

        if unsupported or viewport_limit:
            reason = 'unsupported' if unsupported else 'viewport-limit'
            require(source_visible(session.text(), source), f'{reason} fallback lost its readable source')
            require(not SIXEL.search(bytes(session.child.raw)), f'{reason} fallback produced a graphic')
            session.capture('fallback')
            return {'id': case_id, 'theme': theme, 'columns': columns, 'result': 'source', 'reason': reason}

        session.wait(lambda t: SIXEL.search(bytes(session.child.raw)) is not None, 'case-sixel')
        rasters = capture_graphics(session, 'case-rendered', marker=marker, minimum=1)
        require(len(rasters) == 1, 'Expected one native graphic for ' + case_id)
        require(not source_visible(session.text(), source), 'Supported syntax stayed source for ' + case_id)
        offset = len(session.child.raw)
        session.send(TOGGLE)
        session.wait(lambda t: ready(t, True) and source_visible(t, source), 'case-source')
        require(not SIXEL.search(bytes(session.child.raw[offset:])), 'Source view emitted SIXEL')
        offset = len(session.child.raw)
        session.send(TOGGLE)
        session.wait(lambda t: ready(t, False) and end in t and
                     SIXEL.search(bytes(session.child.raw[offset:])) is not None, 'case-reading-restored')
        restored = capture_graphics(session, 'case-restored', since=offset, background=rasters[0]['cell_background_rgb'], minimum=1)
        require(len(restored) == 1, 'Expected one restored native graphic for ' + case_id)
        return {'id': case_id, 'theme': theme, 'columns': columns, 'result': 'rendered',
                'raster': rasters[0], 'restored': restored[0]}


def mixed(args, evidence, theme, fixture):
    book = evidence / ('mixed-' + theme + '.md')
    book.write_bytes(fixture)
    with Session(args, evidence, 'mixed-' + theme, book, columns=80, rows=24, theme=theme) as session:
        session.wait(lambda t: ready(t, False) and 'POLYOH_TOP' in t and
                     SIXEL.search(bytes(session.child.raw)) is not None, 'mixed-wide')
        wide = capture_graphics(session, 'mixed-wide', marker='POLYOH_TOP', minimum=1)
        offset = len(session.child.raw)
        session.resize(32, 24)
        session.wait(lambda t: ready(t, False) and 'POLYOH_TOP' in t and
                     SIXEL.search(bytes(session.child.raw[offset:])) is not None, 'mixed-narrow')
        narrow = capture_graphics(session, 'mixed-narrow', marker='POLYOH_TOP', since=offset, minimum=1)
        seen = set()
        for page in range(32):
            text = session.text()
            seen.update(re.findall(r'CASE ([A-Z]+-[0-9]+)', text))
            session.capture('mixed-page-' + str(page))
            if 'POLYOH_BOTTOM' in text:
                break
            before = reading_mark(text)
            require(before is not None, 'Missing canonical reading position')
            session.send(b'\x1b[6~')
            session.wait(lambda t: ready(t, False) and reading_mark(t) is not None and
                         (reading_mark(t) != before or 'POLYOH_BOTTOM' in t), 'mixed-page-ready-' + str(page))
        else:
            raise AssertionError('Could not reach mixed-document end in 32 pages')
        require(seen == {case[0] for case in cases(fixture.decode('utf-8-sig'))},
                'Mixed-document page sequence did not expose every case: ' + repr(seen))
        require('Cl' in session.text(), 'Unsupported substitution is not visible at the end')
        session.send(b'\x1b[H')
        session.wait(lambda t: ready(t, False) and 'POLYOH_TOP' in t and reading_mark(t) == (1, 0), 'mixed-home')
        source_offset = len(session.child.raw)
        session.send(TOGGLE)
        session.wait(lambda t: ready(t, True) and 'POLYOH_TOP' in t, 'mixed-source')
        require(not SIXEL.search(bytes(session.child.raw[source_offset:])), 'Mixed source emitted SIXEL')
        session.send(TOGGLE)
        session.wait(lambda t: ready(t, False) and 'POLYOH_TOP' in t, 'mixed-reading')
        offset = len(session.child.raw)
        session.resize(80, 24)
        session.wait(lambda t: ready(t, False) and 'POLYOH_TOP' in t and
                     SIXEL.search(bytes(session.child.raw[offset:])) is not None, 'mixed-restored')
        restored = capture_graphics(session, 'mixed-restored', marker='POLYOH_TOP', since=offset, minimum=1)
        return {'theme': theme, 'seen': sorted(seen), 'wide': wide, 'narrow': narrow,
                'restored': restored, 'checks': session.checks}


def sample(args, evidence, theme):
    """Exercise the shipped sample in an owned session and retain actual output."""
    book = Path(__file__).parent.parent / 'samples/polyhydroxy.md'
    original = book.read_bytes()
    with Session(args, evidence, 'sample-' + theme, book, columns=80, rows=40, theme=theme) as session:
        session.wait(lambda t: ready(t, False) and 'Polyhydroxy examples' in t and
                     SIXEL.search(bytes(session.child.raw)) is not None, 'sample-wide')
        wide = capture_graphics(session, 'sample-wide', marker='Polyhydroxy examples', minimum=1)
        offset = len(session.child.raw)
        session.resize(32, 24)
        session.wait(lambda t: ready(t, False) and 'Polyhydroxy examples' in t and
                     SIXEL.search(bytes(session.child.raw[offset:])) is not None, 'sample-narrow')
        narrow = capture_graphics(session, 'sample-narrow', marker='Polyhydroxy examples', since=offset, minimum=1)
        for page in range(32):
            text = session.text()
            session.capture('sample-page-' + str(page))
            # Borders belong to the viewport, not to the wrapped document text.
            joined = ' '.join(line.strip(' │┃|\t') for line in text.splitlines())
            if re.search(r'End\s+of\s+polyhydroxy\s+examples\.', joined):
                break
            before = reading_mark(text)
            require(before is not None, 'Polyhydroxy sample lost canonical reading position')
            offset = len(session.child.raw)
            session.send(b'\x1b[6~')
            session.wait(lambda t: ready(t, False) and reading_mark(t) is not None and
                         reading_mark(t) != before, 'sample-page-ready-' + str(page))
            if SIXEL.search(bytes(session.child.raw[offset:])):
                capture_graphics(session, 'sample-page-' + str(page), since=offset,
                                 background=wide[0]['cell_background_rgb'], minimum=1)
        else:
            raise AssertionError('Could not reach the sample final paragraph in 32 pages')
        offset = len(session.child.raw)
        session.send(b'\x1b[H')
        session.wait(lambda t: ready(t, False) and 'Polyhydroxy examples' in t and
                     SIXEL.search(bytes(session.child.raw[offset:])) is not None, 'sample-home')
        home = capture_graphics(session, 'sample-home', marker='Polyhydroxy examples', since=offset, minimum=1)
        offset = len(session.child.raw)
        session.resize(80, 40)
        session.wait(lambda t: ready(t, False) and 'Polyhydroxy examples' in t and
                     SIXEL.search(bytes(session.child.raw[offset:])) is not None, 'sample-restored')
        restored = capture_graphics(session, 'sample-restored', marker='Polyhydroxy examples', since=offset, minimum=1)
        require(book.read_bytes() == original, 'Sample changed during capture')
        return {'theme': theme, 'sample_sha256': hashlib.sha256(original).hexdigest(),
                'wide': wide, 'narrow': narrow, 'home': home, 'restored': restored,
                'checks': session.checks}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Reader built with native chemistry.')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New directory for captured evidence.')
    parser.add_argument('--theme', choices=('both', 'dark', 'light'), default='both')
    parser.add_argument('--conpty-dll', type=Path, help='Optional existing Windows ConPTY runtime.')
    args = parser.parse_args()
    args.evidence_dir.mkdir(parents=True, exist_ok=False)
    result = {'passed': False, 'physical_pixels_verified': False, 'host_capabilities': synthetic_graphics_profile(),
              'cases': [], 'mixed': [], 'sample': []}
    try:
        source = FIXTURE.read_bytes()
        fixture_cases = cases(source.decode('utf-8-sig'))
        executable = hashlib.sha256(args.exe.read_bytes()).hexdigest()
        result['exe_sha256'] = executable
        result['fixture_sha256'] = hashlib.sha256(source).hexdigest()
        for theme in (('dark', 'light') if args.theme == 'both' else (args.theme,)):
            for columns in (80, 32):
                for case in fixture_cases:
                    result['cases'].append(one_case(args, args.evidence_dir, theme, columns, case))
            result['mixed'].append(mixed(args, args.evidence_dir, theme, source))
            result['sample'].append(sample(args, args.evidence_dir, theme))
        require(hashlib.sha256(args.exe.read_bytes()).hexdigest() == executable, 'Executable changed during capture')
        require(FIXTURE.read_bytes() == source, 'Fixture changed during capture')
        result['passed'] = True
    except Exception as error:
        result['error'] = str(error)
    (args.evidence_dir / 'result.json').write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    print(json.dumps(result, indent=2))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
