# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Focused native two-page Reader checks through Windows ConPTY or Linux PTY.
Run: python tests/two_page_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Requires Python3 and a built Reader with native PDF and DjVu support. Uses only
original repository samples and private state; creates fixtures, VT, reconstructed
text/color frames and JSON in a new directory. Starts and closes owned hidden
children. Optional --conpty-dll chooses an existing Windows runtime.
Exit: 0 pass/help, 1 assertion/runtime/I/O failure, 2 invalid arguments.
Reconstructed transport frames do not establish physical terminal pixel fidelity.
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET
import zipfile

sys.dont_write_bytecode = True
from native_smoke import reading_mark, require, synthetic_graphics_profile
from reader_ui_smoke import Session, clickCaption, fixtures, menuAction


def settings_visible(text):
    # Scrollable preference rows can be offscreen; the modal footer stays visible.
    return 'Settings' in text and '[ Close ]' in text


def choose_layout(session, state, caption):
    menuAction(session, 'Settings', 'layout-settings-menu')
    session.wait(settings_visible, 'layout-settings-open')
    clickCaption(session, '[ ' + caption + ' ]')
    mode = 'two-pages' if caption == 'Two pages' else 'one-page'
    session.wait(lambda t: (state / 'layout-selection.xml').exists() and
                 ET.parse(state / 'layout-selection.xml').getroot().get('mode') == mode,
                 'layout-settings-persisted-' + mode)
    session.send(b'\x1b')
    session.wait(lambda t: not settings_visible(t), 'layout-settings-closed')
    session.send(b'\x1b')
    session.wait(lambda t: 'Menu / Tab focus' not in t, 'layout-reading-focus')
    # Dismiss the setting notice so the committed position becomes observable.
    session.send(b'\x1b')
    session.idle()


def fixed_ready(text, spread, page):
    value = f'pages {spread}-{min(spread + 1, 3)}/3 | active {page}'
    return value in text and 'Loading' not in text and 'failed' not in text


def fixed_pages(args, evidence):
    checks = []
    samples = Path(__file__).resolve().parents[1] / 'samples'
    for name in ['format-original.pdf', 'format-original.djvu', 'comic-demo.cbz']:
        for theme in ['dark', 'light']:
            stem = Path(name).suffix[1:] + '-' + theme
            state = evidence / ('state-' + stem)
            with Session(args, evidence, stem, samples / name, columns=144, rows=36,
                         theme=theme, state=state) as session:
                session.wait(lambda t: 'page 1/3' in t and 'Loading' not in t, 'one-page-start')
                choose_layout(session, state, 'Two pages')
                session.wait(lambda t: fixed_ready(t, 1, 1), 'two-pages-committed')
                session.send(b'\x1b[6~')
                session.wait(lambda t: fixed_ready(t, 3, 3), 'odd-final-spread')
                session.send(b'\x1b[6~')
                session.idle()
                require(fixed_ready(session.text(), 3, 3), 'Paging past the final spread changed the selected page')
                session.capture('final-spread-no-op')
                session.resize(48, 18)
                session.wait(lambda t: 'page 3/3' in t and 'pages ' not in t and 'Loading' not in t,
                             'narrow-active-page-fallback')
                require(ET.parse(state / 'layout-selection.xml').getroot().get('mode') == 'two-pages',
                        'Narrow fallback overwrote the requested two-page layout')
                session.resize(144, 36)
                session.wait(lambda t: fixed_ready(t, 3, 3), 'wide-restores-spread')
                session.send(b'\x1b[5~')
                session.wait(lambda t: fixed_ready(t, 1, 1), 'previous-adjacent-spread')
                checks += session.checks
            with Session(args, evidence, stem + '-restart', samples / name, columns=144, rows=36,
                         theme=theme, state=state) as session:
                session.wait(lambda t: fixed_ready(t, 1, 1), 'saved-layout-restored-on-restart')
                choose_layout(session, state, 'One page')
                session.wait(lambda t: 'page 1/3' in t and 'pages ' not in t and 'Loading' not in t,
                             'one-page-choice-restored')
                checks += session.checks
    return checks


def text_fixtures(evidence, plain):
    paragraphs = ['TEXT START'] + [f'BODY LINE {i:03d} Original reading content.' for i in range(120)]
    body = ''.join('<p>' + text + '</p>' for text in paragraphs)
    fb2 = evidence / 'two-page.fb2'
    fb2.write_text('<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0">'
                   '<description><title-info><book-title>Original two-page test</book-title>'
                   '</title-info></description><body><section>' + body +
                   '</section></body></FictionBook>', encoding='utf-8')
    epub = evidence / 'two-page.epub'
    with zipfile.ZipFile(epub, 'w') as archive:
        archive.writestr('mimetype', 'application/epub+zip')
        archive.writestr('META-INF/container.xml',
                         '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">'
                         '<rootfiles><rootfile full-path="book.opf" media-type="application/oebps-package+xml"/>'
                         '</rootfiles></container>')
        archive.writestr('book.opf',
                         '<package version="3.0" unique-identifier="id" xmlns="http://www.idpf.org/2007/opf">'
                         '<metadata xmlns:dc="http://purl.org/dc/elements/1.1/"><dc:identifier id="id">original</dc:identifier>'
                         '<dc:title>Original two-page test</dc:title><dc:language>en</dc:language></metadata>'
                         '<manifest><item id="body" href="body.xhtml" media-type="application/xhtml+xml"/></manifest>'
                         '<spine><itemref idref="body"/></spine></package>')
        archive.writestr('body.xhtml',
                         '<html xmlns="http://www.w3.org/1999/xhtml"><head><title>Original</title></head><body>' +
                         body + '</body></html>')
    return [plain, fb2, epub]


def body_columns(text):
    return {match.start() for row in text.splitlines() for match in re.finditer(r'BODY LINE (\d{3})', row)}


def text_columns(args, evidence, plain):
    checks = []
    for book in text_fixtures(evidence, plain):
        for theme in ['dark', 'light']:
            stem = book.suffix[1:] + '-' + theme
            state = evidence / ('state-text-' + stem)
            with Session(args, evidence, 'text-' + stem, book, columns=144, rows=36,
                         theme=theme, state=state) as session:
                session.wait(lambda t: 'TEXT START' in t and reading_mark(t) == (1, 0), 'text-one-page')
                choose_layout(session, state, 'Two pages')
                session.wait(lambda t: 'TEXT START' in t and reading_mark(t) == (1, 0) and len(body_columns(t)) == 2,
                             'text-two-pages')
                screen = session.capture('two-columns-read-order')
                observed = []
                for row, cells in enumerate(screen.grid):
                    for match in re.finditer(r'BODY LINE (\d{3})', ''.join(cells)):
                        observed.append((match.start(), row, int(match[1])))
                require(len({x for x, _, _ in observed}) == 2, 'Text does not occupy two distinct reading columns')
                ordered = [value for _, _, value in sorted(observed)]
                require(ordered == list(range(len(ordered))), 'Initial text spread repeats or skips a paragraph')
                session.send(b'\x1b[6~')
                session.wait(lambda t: (reading_mark(t) or (0, 0)) > (1, 0), 'text-next-full-spread')
                mark = reading_mark(session.text())
                session.resize(48, 18)
                session.wait(lambda t: reading_mark(t) == mark and len(body_columns(t)) == 1,
                             'text-narrow-preserves-anchor')
                session.resize(144, 36)
                session.wait(lambda t: reading_mark(t) == mark and len(body_columns(t)) == 2,
                             'text-wide-preserves-anchor')
                checks += session.checks
    return checks


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built Reader executable with PDF/DjVu support.')
    parser.add_argument('--evidence-dir', type=Path, required=True,
                        help='New directory for original fixtures, private state and captured results; must not exist.')
    parser.add_argument('--conpty-dll', type=Path, help='Windows only: existing ConPTY runtime; default system runtime.')
    args = parser.parse_args()
    try:
        evidence = args.evidence_dir.resolve()
        evidence.mkdir(parents=True, exist_ok=False)
        plain, _ = fixtures(evidence)
        checks = text_columns(args, evidence, plain) + fixed_pages(args, evidence)
        (evidence / 'summary.json').write_text(json.dumps({
            'passed': True, 'checks': checks, 'physical_pixels_verified': False,
            'host_capabilities': synthetic_graphics_profile(),
        }, indent=2) + '\n')
        print(f'Passed {len(checks)} native two-page observations.')
    except Exception as error:
        print(f'{type(error).__name__}: {error}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
