# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check shared native Reader dialog appearance through real terminal output.

Run: python tests/dialog_appearance_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR
Uses original local FB2/Markdown fixtures and isolated state only. Checks rounded
frame titles without a duplicate heading row, keyboard cancellation, readonly
paths, editor drafts through resize, and existing overlay shadows in dark/light
at 32/48 columns. Basic covers Document info, Open book and Settings; remaining
covers Bookmarks, Text encoding, Link addresses, Rename book and
Select directory. --scenario defaults to all; library resumes only the library-dialog group.
--profile narrows a saved profile.
--scenario sizing audits all eight modal kinds and checks useful widths at 80x25,
160 columns and 32 columns, including bookmark selection/draft and readonly paths.
Use --profile dark-80|light-80 only with sizing.
Requires Python3 and a built Reader. --conpty-dll optionally selects an existing
Windows runtime. Writes VT, input traces, cell/color JSON and summary to a NEW
directory; starts/closes only owned hidden children. No builds, user state/books,
external catalogues, clipboard copies or dependency installs. Captures reconstruct
terminal cells with approximate fonts; they do not prove physical pixels/FPS.
Exit 0 pass/help, 1 check/runtime/I/O failure, 2 invalid arguments. --help requires
no executable, creates nothing and starts no process.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys
import traceback

sys.dont_write_bytecode = True
from native_smoke import reading_mark, require
from reader_ui_smoke import Session as TerminalSession, clickCaption, waitSettled
from relink_ui_smoke import book_bytes
from markdown_source_smoke import activate
from document_heading_smoke import focus_field, field_row
from relocation_ui_smoke import fill_name
from bookmarks_smoke import add, show, close, rename

ESCAPE = b'\x1b'
ENTER = b'\r'


class Session(TerminalSession):
    """Avoid clearing a ConPTY surface for a no-op size request."""

    def resize(self, columns, rows):
        if self.sizes[-1][1:] == (columns, rows):
            return
        super().resize(columns, rows)

def frame(screen, title):
    rows = [''.join(row) for row in screen.grid]
    top = next(y for y, line in enumerate(rows) if f'[ {title} ]' in line and '╭' in line)
    caption = rows[top].index(f'[ {title} ]')
    left = rows[top].rfind('╭', 0, caption)
    right = rows[top].index('╮', caption)
    bottom = next(y for y in range(top + 1, len(rows)) if rows[y][left] == '╰' and rows[y][right] == '╯')
    require(rows[top][left:left + 4] == '╭─[ ', 'Frame title lost the rounded corner or leading stroke')
    x = rows[top].index(title)
    fg, bg, bold = screen.colors[top][x]
    require(bold and fg != bg, 'Frame title must be readable and bold')
    require(bg == screen.colors[top][left][1], 'Frame caption background differs from its frame')
    require(not any(row[left + 1:right].strip() == title for row in rows[top + 1:bottom]),
            'Frame title duplicated as a body heading')
    return top, left, bottom, right


def checked_dialog(session, title, label, predicate=lambda _: True):
    waitSettled(session, lambda t: f'[ {title} ]' in t and predicate(t), label)
    frame(session.observe(), title)


def return_to_reading(session, label):
    for _ in range(3):
        if not any('╭─[' in row for row in session.text().splitlines()):
            break
        session.send(ESCAPE)
        session.idle()
    if 'Menu / Tab focus' in session.text():
        session.send(b'\x1bOQ')
    waitSettled(session, lambda t: 'Menu / Tab focus' not in t and reading_mark(t) is not None, label)


def basic(args, out, book, theme, width):
    name = f'basic-{theme}-{width}'
    with Session(args, out, name, book, columns=width, rows=24, theme=theme, state=out/(name+'-state')) as s:
        origin = reading_mark(waitSettled(s, lambda t: reading_mark(t) is not None, '01-reading'))
        activate(s, 'Document info', '02-info-menu')
        checked_dialog(s, 'Document info', '03-info', lambda t: 'Copy path' in t)
        focus_field(s, 'Path (')
        s.send(b'IGNORED\x1b[F')
        waitSettled(s, lambda t: book.name[-12:] in field_row(t, 'Path (') and 'IGNORED' not in field_row(t, 'Path ('),
                    '04-readonly-path-end')
        s.resize(32 if width == 48 else 48, 24)
        checked_dialog(s, 'Document info', '04-info-resize')
        s.send(b'IGNORED\x1b[F')
        waitSettled(s, lambda t: book.name[-12:] in field_row(t, 'Path (') and 'IGNORED' not in field_row(t, 'Path ('),
                    '04-path-focus-restored')
        s.resize(width, 24)
        checked_dialog(s, 'Document info', '04-info-resize-back')
        s.send(ESCAPE)
        return_to_reading(s, '05-info-closed')
        require(reading_mark(s.text()) == origin, 'Dialog changed the reading position')
        s.resize(32 if width == 48 else 48, 24)
        waitSettled(s, lambda t: reading_mark(t) == origin and '[ Document info ]' not in t, '05-no-resurrection')
        s.resize(width, 24)
        waitSettled(s, lambda t: reading_mark(t) == origin, '05-reading-resize-back')
        s.send(b'\x0f')
        checked_dialog(s, 'Open book', '06-open-book', lambda t: 'Path' in t)
        for changed in (32, 48, width):
            s.resize(changed, 24)
            checked_dialog(s, 'Open book', f'07-open-resize-{changed}', lambda _: s.observe().columns == changed)
        s.send(ESCAPE)
        return_to_reading(s, '08-open-closed')
        require(reading_mark(s.text()) == origin, 'Dialog changed the reading position')
        activate(s, 'Settings', '09-settings-menu')
        checked_dialog(s, 'Settings', '10-settings', lambda t: 'Pages' in t)
        s.send(b'\x1b[B\x1b[A')
        s.resize(32 if width == 48 else 48, 24)
        checked_dialog(s, 'Settings', '11-settings-resize')
        s.send(ESCAPE)
        return_to_reading(s, '12-settings-closed')
        require(reading_mark(s.text()) == origin, 'Dialog changed the reading position')
        checks = list(s.checks)
    return dict(name=name, checks=checks)


def shadow_cells(before, after, box):
    top, left, bottom, right = box
    points = [(x,y) for y in range(top+1,min(bottom+2,after.rows))
              for x in range(right+1,min(right+3,after.columns))]
    if bottom+1 < after.rows:
        points += [(x,bottom+1) for x in range(left+2,min(right+3,after.columns))]
    def tinted(a,b):
        old = tuple(int(a[i:i+2],16) for i in (1,3,5))
        new = tuple(int(b[i:i+2],16) for i in (1,3,5))
        return old != new and all(abs(new[i] - old[i]*.65) <= 2 for i in range(3))
    return [(x,y) for x,y in points if tinted(before.colors[y][x][1], after.colors[y][x][1])]


def remaining(args, out, book, markdown, theme, width):
    name = f'remaining-{theme}-{width}'
    state = out/(name+'-state')
    with Session(args, out, name, book, columns=width, rows=24, theme=theme, state=state) as s:
        waitSettled(s, lambda t: reading_mark(t) is not None, '01-reading')
        add(s,state,1,'02-mark-added')
        s.send(ESCAPE)
        waitSettled(s,lambda t:reading_mark(t) is not None,'03-before')
        before=s.observe()
        show(s,'04-bookmarks')
        box=frame(s.observe(),'Bookmarks')
        shadow=shadow_cells(before,s.observe(),box)
        require(shadow,'Existing panel shadow disappeared')
        rename(s,state,'Saved place','05-rename',resize=True)
        s.resize(width, 24)
        checked_dialog(s, 'Bookmarks', '05-restore-profile-width')
        frame(s.observe(),'Bookmarks')
        close(s,'06-bookmarks-closed')
        after=s.observe()
        require(all(after.colors[y][x][1]==before.colors[y][x][1] for x,y in shadow),'Dismiss left a shadow artifact')
        checks=list(s.checks)
    checks += remaining_markdown(args, out, markdown, theme, width)['checks']
    checks += remaining_library(args, out, book, theme, width)['checks']
    return dict(name=name, shadow_cells=len(shadow), checks=checks)


def remaining_markdown(args, out, markdown, theme, width):
    name = f'remaining-{theme}-{width}'
    checks = []
    with Session(args,out,name+'-markdown',markdown,columns=width,rows=24,theme=theme,state=out/(name+'-markdown-state')) as s:
        waitSettled(s,lambda t:reading_mark(t) is not None,'01-markdown')
        s.send(b'\x1be')
        checked_dialog(s,'Text encoding','02-encoding')
        s.send(ESCAPE)
        return_to_reading(s,'03-encoding-closed')
        activate(s,'Link addresses','04-links-menu')
        checked_dialog(s,'Link addresses','05-links',lambda t:'Address (' in t)
        s.send(ESCAPE)
        return_to_reading(s,'06-links-closed')
        checks += s.checks
    return dict(name=name+'-markdown', checks=checks)


def remaining_library(args, out, book, theme, width):
    name = f'remaining-{theme}-{width}'
    checks = []
    folder = out/(name+'-books')
    folder.mkdir()
    local=folder/'local.fb2'
    local.write_bytes(book_bytes())
    other = folder / 'another-book.fb2'
    other.write_bytes(book_bytes().replace(b'Relink Fixture Book', b'Other library title'))
    with Session(args,out,name+'-library',None,columns=width,rows=24,theme=theme,state=out/(name+'-library-state'),
                 extra_args=['--library-root',folder]) as s:
        waitSettled(s,lambda t:'Relink Fixture' in t and 'Ready' in t,'01-library')
        clickCaption(s,'Rename')
        checked_dialog(s,'Rename book','02-rename')
        fill_name(s,'draft.fb2')
        waitSettled(s,lambda t:'draft.fb2' in t,'03-rename-draft')
        s.resize(32 if width == 48 else 48,24)
        checked_dialog(s,'Rename book','04-rename-resize',lambda t:'draft.fb2' in t)
        s.send(ESCAPE)
        waitSettled(s,lambda t:'[ Rename book ]' not in t and 'Find file' in t,'05-rename-cancelled')
        require(local.exists() and other.exists() and not (folder/'draft.fb2').exists(),'Cancelling rename changed the file')
        clickCaption(s,'Move')
        checked_dialog(s,'Select directory','06-folder')
        s.resize(32 if s.observe().columns == 48 else 48, 24)
        checked_dialog(s, 'Select directory', '06-folder-resize')
        s.send(ESCAPE)
        waitSettled(s,lambda t:'[ Select directory ]' not in t and 'Find file' in t,'07-move-cancelled')
        require(local.exists() and other.exists(),'Cancelling Move changed the file')
        checks += s.checks
    return dict(name=name+'-library', checks=checks)


def sizing(args, out, book, markdown, theme):
    """Check useful widths, complete labels and keyboard state through resize."""
    name = f'sizing-{theme}'
    state = out / (name + '-state')
    dimensions = []
    with Session(args, out, name, book, columns=80, rows=25, theme=theme, state=state) as session:
        waitSettled(session, lambda text: reading_mark(text) is not None, '01-reading')
        for index in range(3):
            add(session, state, index + 1, f'02-add-{index}')
            show(session, f'03-list-{index}')
            session.send(b'\x1b[F')
            waitSettled(session, lambda text: f'{index + 1} / {index + 1}' in text, f'03-select-new-{index}')
            rename(session, state, f'Place {index + 1}: a clearly named chapter with a useful description',
                   f'04-name-{index}')
            close(session, f'05-close-{index}')
            if index < 2:
                before = reading_mark(session.text())
                session.send(b'\x1b[6~')
                waitSettled(session, lambda text: reading_mark(text) != before, f'06-next-{index}')
        show(session, '07-list')
        session.send(b'\x1b[F')
        waitSettled(session, lambda text: '3 / 3' in text, '08-last-selected')
        for columns, rows in ((80, 25), (160, 40), (32, 25), (80, 25)):
            session.resize(columns, rows)
            checked_dialog(session, 'Bookmarks', f'09-list-{columns}', lambda text: '3 / 3' in text)
            top, left, bottom, right = frame(session.observe(), 'Bookmarks')
            width = right - left + 1
            require(width <= columns - 2, 'Bookmark frame escaped its viewport')
            require(width >= min(columns - 4, 90), 'Bookmark list still shrinks to its buttons')
            if columns >= 80:
                require('Place 3: a clearly named chapter with a useful description' in session.text(),
                        'Wide dialog still clips an ordinary bookmark name')
            dimensions.append(dict(dialog='Bookmarks', columns=columns, rows=rows, width=width))
        session.send(b'\x1bOQ')
        checked_dialog(session, 'Bookmarks', '10-edit', lambda text: 'Bookmark name' in text)
        session.send(b'\x01' + b'\x1b[3~' * 256 + b'Draft retained')
        waitSettled(session, lambda text: 'Draft retained' in text, '10-draft')
        for columns in (32, 160, 80):
            session.resize(columns, 25)
            checked_dialog(session, 'Bookmarks', f'11-draft-{columns}', lambda text: 'Draft retained' in text)
        session.send(ESCAPE)
        checked_dialog(session, 'Bookmarks', '12-edit-cancelled', lambda text: 'Rename F2' in text)
        close(session, '13-list-closed')
        activate(session, 'Document info', '14-info-menu')
        for columns in (80, 160, 32, 80):
            session.resize(columns, 25)
            checked_dialog(session, 'Document info', f'15-info-{columns}', lambda text: 'Copy path' in text)
            top, left, bottom, right = frame(session.observe(), 'Document info')
            width = right - left + 1
            require(width <= columns - 2 and width >= min(columns - 4, 78),
                    'Document info does not use a readable bounded width')
            if columns >= 80:
                require(book.name in field_row(session.text(), 'File ('), 'Filename still needs horizontal scrolling')
            focus_field(session, 'Path (')
            session.send(b'IGNORED\x1b[F')
            waitSettled(session, lambda text: book.name[-12:] in field_row(text, 'Path (') and
                        'IGNORED' not in field_row(text, 'Path ('), f'16-path-{columns}')
            dimensions.append(dict(dialog='Document info', columns=columns, rows=25, width=width))
        session.send(ESCAPE)
        return_to_reading(session, '17-finished')
    # The existing checks cover the remaining modal inventory, without rebuilding.
    other = basic(args, out, book, theme, 80)
    rest = remaining(args, out, book, markdown, theme, 80)
    return dict(name=name, dimensions=dimensions, other_dialog_checks=other['checks'] + rest['checks'])


def main():
    parser=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe',type=Path,help='Existing Reader executable; required except --help')
    parser.add_argument('--conpty-dll',type=Path,help='Optional existing Windows ConPTY runtime')
    parser.add_argument('--evidence-dir',type=Path,help='New private output directory; required except --help')
    parser.add_argument('--scenario',choices=('all','basic','remaining','library','sizing'),default='all')
    parser.add_argument('--profile',choices=('dark-48','dark-32','light-48','light-32','dark-80','light-80'))
    args=parser.parse_args()
    if not args.exe or not args.evidence_dir:parser.error('--exe and --evidence-dir are required')
    if args.profile and ((args.scenario == 'sizing') != args.profile.endswith('-80')):
        parser.error('sizing profiles use -80; other scenarios use -32 or -48')
    out=args.evidence_dir
    out.mkdir(parents=True,exist_ok=False)
    book=out/'a-long-original-book-filename-for-document-info.fb2'
    book.write_bytes(book_bytes())
    markdown=out/'links.md'
    markdown.write_text('# Original fixture\n\n[Example address](https://example.org/document).\n',encoding='utf-8')
    result=dict(passed=False,exe_sha256=hashlib.sha256(args.exe.read_bytes()).hexdigest(),profiles=[])
    try:
        for theme in ('dark','light'):
            if args.scenario == 'sizing':
                if not args.profile or args.profile == f'{theme}-80':
                    result['profiles'].append(sizing(args,out,book,markdown,theme))
                continue
            for width in (48,32):
                if args.profile and args.profile!=f'{theme}-{width}':continue
                if args.scenario in ('all','basic'):result['profiles'].append(basic(args,out,book,theme,width))
                if args.scenario in ('all','remaining'):result['profiles'].append(remaining(args,out,book,markdown,theme,width))
                if args.scenario == 'library':result['profiles'].append(remaining_library(args,out,book,theme,width))
        result['passed']=True
    except Exception:
        result['error']=traceback.format_exc()
        raise
    finally:
        (out/'summary.json').write_text(json.dumps(result,indent=2)+'\n',encoding='utf-8')
    print('Shared native dialog appearance checks passed.')


if __name__=='__main__':
    main()
