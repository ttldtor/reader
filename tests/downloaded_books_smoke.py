# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Check the downloaded-book surface through actual hidden Reader sessions.
Run: python tests/downloaded_books_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR.
Requires Python3 and a built Reader; never builds. Default: dark/light48x20 with
32/112-column resize, empty list, pages/search/selection, card, full path, local
open, missing/restored copy and offline restart. --conpty-dll selects an existing
Windows runtime (default system). Uses an owned loopback catalogue, one real
original-book acquisition, then106 original SQLite fixture publications to
exercise paging; an ordinary scanned book must stay outside Downloads. Fixtures,
states, VT/input/color/JSON evidence are written only into a NEW directory.
Only owned child processes/server/files are touched; no user books/state/public
providers, clipboard calls, deletion or auto-cleanup actions. One owned fixture
file is temporarily removed and restored in finally to check missing-copy UI.
Exit0 pass/help,1 failure,2 invalid arguments. --help creates nothing and starts
no process. Captures reconstruct real terminal cells, not physical pixels/FPS.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import sqlite3
import sys
sys.dont_write_bytecode = True
from native_smoke import require
from reader_ui_smoke import Session, waitSettled, clickCaption, editField
from markdown_source_smoke import activate
from document_heading_smoke import focus_field, field_row
from opds_acquisition_smoke import Catalogue, TITLE, BODY, acquisitions

F1, ENTER, DOWN = b'\x1bOP', b'\r', b'\x1b[B'
TOTAL = 107


def position(text):
    match = re.search(r'Downloads (\d+)/(\d+)', text)
    return tuple(map(int, match.groups())) if match else (0, 0)


def ready(text, total=TOTAL):
    return 'Downloaded books' in text.splitlines()[0] and position(text)[1] == total and 'Downloads | Ready' in text


def open_downloads(s, label, total=TOTAL):
    activate(s, 'Downloads', label + '-menu')
    waitSettled(s, lambda t: ready(t, total), label)


def book_bytes(index):
    return f'''<?xml version="1.0" encoding="UTF-8"?><FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0"><description><title-info><author><last-name>Fixture Author</last-name></author><book-title>Downloaded volume {index:03d}</book-title></title-info></description><body><section><p>DOWNLOADED_READING_BODY_{index:03d}</p></section></body></FictionBook>'''.encode()


def seed(args, out, control, control_root, server):
    state, downloads = out/'seed-state', out/'owned-downloads'
    with Session(args, out, 'seed-acquisition', None, columns=48, rows=28, theme='dark', state=state,
                 extra_args=['--opds', server.url, '--download-dir', downloads, '--library-root', control_root]) as s:
        waitSettled(s, lambda t: TITLE in t and 'Ready' in t, '01-provider-book')
        s.send(ENTER)
        waitSettled(s, lambda t: 'Download FB2' in t and 'OPDS 1/2' in t, '02-chosen-format')
        s.send(ENTER)
        waitSettled(s, lambda t: BODY in t, '03-acquired-reading')
        require(server.book_requests() == 1, 'Expected one real fixture acquisition')
        s.send(F1)
        waitSettled(s, lambda t: 'Open FB2' in t, '04-return-opds')
        clickCaption(s, 'Local books')
        waitSettled(s, lambda t: 'Control-only library book' in t and 'Ready' in t, '05-indexed-control')
    files = {}
    with sqlite3.connect(state/'library.sqlite') as db:
        db.row_factory = sqlite3.Row
        original_id = db.execute('SELECT publication FROM opds_acquisitions').fetchone()[0]
        publication = dict(db.execute('SELECT * FROM publications WHERE id=?', (original_id,)).fetchone())
        children = {table:[dict(row) for row in db.execute(f'SELECT * FROM {table} WHERE publication=?', (original_id,))]
                    for table in ('authors','identifiers','local_locations','source_origins','opds_acquisitions')}
        next_id = db.execute('SELECT max(id) FROM publications').fetchone()[0] + 1
        def insert(table, values):
            db.execute(f'INSERT INTO {table} ({",".join(values)}) VALUES ({",".join("?" for _ in values)})', tuple(values.values()))
        for index in range(1, TOTAL):
            path = downloads/f'reader-opds-fixture-{index:03d}-original-book.fb2'
            data = book_bytes(index);path.write_bytes(data);files[index] = path
            row = publication.copy();row.update(id=next_id, title=f'Downloaded volume {index:03d}',
                                                title_sort=f'downloaded volume {index:03d}', search=f'downloaded volume {index:03d} fixture author fb2')
            insert('publications', row)
            for table, originals in children.items():
                for original in originals:
                    row = original.copy();row['publication'] = next_id
                    if table == 'local_locations':row.update(path=str(path.resolve()),size=len(data))
                    elif table == 'source_origins':row.update(id=f'urn:downloads-fixture:{index}')
                    elif table == 'opds_acquisitions':row.update(entry=f'urn:downloads-fixture:{index}')
                    insert(table, row)
            next_id += 1
        # Removing OUR saved bookmark must not remove acquired publications.
        db.execute('DELETE FROM saved_catalogues')
        require(db.execute('SELECT count(*) FROM opds_acquisitions').fetchone()[0] == TOTAL, 'Fixture count differs')
    return state, downloads, files


def path_info(s, path, label):
    clickCaption(s, '[ Full path ]' if s.sizes[-1][1] >= 40 else '[ Path ]')
    waitSettled(s, lambda t: 'Document info' in t and 'File (' in t and 'Copy path' in t, label+'-dialog')
    for caption,value,name in [('File (',path.name,'file'),('Path (',str(path.resolve()),'path')]:
        focus_field(s, caption);s.send(b'\x1b[H')
        waitSettled(s, lambda t: value[:12] in field_row(t, caption), label+'-'+name+'-start')
        s.send(b'\x1b[F')
        waitSettled(s, lambda t: value[-14:] in field_row(t, caption), label+'-'+name+'-end')
    s.send(b'\x1b')
    waitSettled(s, lambda t: 'Copy path' not in t, label+'-closed')


def profile(args, out, state, control, files, server, theme):
    state_copy = out/(theme+'-state');shutil.copytree(state,state_copy)
    original_rows = acquisitions(state_copy)
    requests = len(server.requests)
    with Session(args, out, theme, control, columns=48, rows=20, theme=theme, state=state_copy) as s:
        waitSettled(s, lambda t: 'CONTROL_READING_BODY' in t, '01-control-reading')
        open_downloads(s, '02-download-list')
        require('Folders' not in s.text() and 'Cancel scan' not in s.text(), 'Folder controls leaked into Downloads')
        s.send(DOWN*5)
        waitSettled(s, lambda t: ready(t) and position(t)[0]==6, '03-keyboard-selection')
        s.send(b'\x1b[6~')
        waitSettled(s, lambda t: ready(t) and 6 < position(t)[0] <= 100, '04-page-scroll')
        clickCaption(s, '[ Next ]')
        waitSettled(s, lambda t: ready(t) and position(t)[0]==101 and 'Downloaded volume 101' in t, '05-next-result-page')
        editField(s,'Search','volume 106')
        waitSettled(s, lambda t: ready(t,1) and 'Downloaded volume 106' in t, '06-filtered-download')
        path_info(s, files[106], '07-list-identity')
        clickCaption(s, '[ Details ]')
        waitSettled(s, lambda t: 'Back to list' in t and 'Downloaded volume 106' in t and 'Book details' in t, '08-download-card')
        path_info(s, files[106], '09-card-identity')
        clickCaption(s, '[ Open book ]')
        waitSettled(s, lambda t: 'DOWNLOADED_READING_BODY_106' in t and 'Downloaded books' not in t.splitlines()[0], '10-local-open')
        s.send(F1)
        waitSettled(s, lambda t: ready(t,1) and 'Downloaded volume 106' in t, '11-reading-return')
        editField(s,'Search','',old='volume 106')
        waitSettled(s, lambda t: ready(t) and position(t)[0]==1, '12-clear-search')
        # Card return gives explicit list focus before keyboard selection.
        clickCaption(s, '[ Details ]')
        waitSettled(s, lambda t: 'Back to list' in t and 'Book details' in t, '13-card-for-focus')
        clickCaption(s, '[ Back to list ]')
        waitSettled(s, lambda t: ready(t), '14-back-to-list')
        s.send(DOWN)
        waitSettled(s, lambda t: ready(t) and position(t)[0]==2, '15-missing-target')
        path=files[2];data=path.read_bytes()
        try:
            path.unlink()
            clickCaption(s,'[ Refresh ]')
            waitSettled(s, lambda t: ready(t) and '[missing]' in t and position(t)[0]==2, '16-missing-copy')
            clickCaption(s,'[ Open ]')
            waitSettled(s, lambda t: 'Downloaded copy is unavailable' in t and 'Downloaded books' in t.splitlines()[0], '17-missing-open-stays-local')
            clickCaption(s,'[ Details ]')
            waitSettled(s, lambda t: 'Local copy unavailable' in t and 'Downloaded volume 002' in t, '18-missing-card')
            path_info(s,path,'19-missing-path')
            clickCaption(s,'[ Back to list ]')
            waitSettled(s, lambda t: 'Downloads | Ready' in t, '20-missing-back')
        finally:
            path.write_bytes(data)
        clickCaption(s,'[ Refresh ]')
        waitSettled(s, lambda t: ready(t) and '[missing]' not in t, '21-copy-restored')
        for columns,rows,label in [(32,20,'22-compact'),(112,28,'23-wide'),(48,20,'24-narrow-return')]:
            offset=len(s.child.raw);s.resize(columns,rows)
            waitSettled(s, lambda t: b'\x1b[?2026l' in bytes(s.child.raw[offset:]) and s.observe().columns==columns and ready(t) and 'Refresh' in t and ('Full path' if columns>=40 else '[ Path ]') in t, label)
        clickCaption(s,'Local books')
        waitSettled(s, lambda t: 'Control-only library book' in t and 'Ready' in t and 'Downloads |' not in t, '25-general-library')
        open_downloads(s,'26-downloads-again')
        require('Control-only library book' not in s.text(), 'Ordinary book leaked into acquired-only list')
        require(len(server.requests)==requests, 'Downloaded surface made a network request')
        require(acquisitions(state_copy)==original_rows, 'Downloaded surface mutated acquisition records')
        return {'theme':theme,'passed':True,'checks':list(s.checks),'network_requests':len(server.requests)-requests,'acquisition_records_unchanged':True}


def compact_card(args, out, state, control, path, theme):
    with Session(args,out,'compact-card-'+theme,control,columns=32,rows=20,theme=theme,state=state) as s:
        waitSettled(s,lambda t:'CONTROL_READING_BODY' in t,'01-reading')
        open_downloads(s,'02-downloads')
        clickCaption(s,'[ Details ]')
        waitSettled(s,lambda t:'[ Back ]' in t and '[ Open ]' in t and '[ Path ]' in t and 'Book details' in t,'03-compact-card')
        path_info(s,path,'04-compact-path')
        clickCaption(s,'[ Back ]')
        waitSettled(s,lambda t:ready(t),'05-compact-return')
        return {'theme':theme,'passed':True,'checks':list(s.checks)}


def main():
    parser=argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe',required=True,type=Path,help='Existing Reader executable; never builds.')
    parser.add_argument('--evidence-dir',required=True,type=Path,help='New fixture/evidence directory; must not exist.')
    parser.add_argument('--conpty-dll',type=Path,help='Existing Windows runtime; default system runtime.')
    args=parser.parse_args();out=args.evidence_dir.resolve();out.mkdir(parents=True,exist_ok=False)
    result={'passed':False,'physical_pixels_verified':False,'profiles':[],'executable_sha256':hashlib.sha256(args.exe.read_bytes()).hexdigest()}
    try:
        root=out/'ordinary-books';root.mkdir();control=root/'control.fb2'
        control.write_bytes(book_bytes(0).replace(b'Downloaded volume 000',b'Control-only library book').replace(b'DOWNLOADED_READING_BODY_000',b'CONTROL_READING_BODY'))
        for theme in ('dark','light'):
            with Session(args,out,'empty-'+theme,control,columns=48,rows=20,theme=theme,state=out/('empty-state-'+theme)) as s:
                waitSettled(s,lambda t:'CONTROL_READING_BODY' in t,'reading')
                open_downloads(s,'empty-downloads',0)
                require('No downloads yet' in s.text() and 'Remove' not in s.text() and 'Delete' not in s.text(),'Empty download surface differs')
                s.send(F1);waitSettled(s,lambda t:'CONTROL_READING_BODY' in t and 'Downloaded books' not in t.splitlines()[0],'empty-return')
        with Catalogue() as server:
            state,downloads,files=seed(args,out,control,root,server)
            for theme in ('dark','light'):result['profiles'].append(profile(args,out,state,control,files,server,theme))
            result['compact_cards']=[compact_card(args,out,out/(theme+'-state'),control,files[1],theme) for theme in ('dark','light')]
            result['http_requests']=server.requests;require(server.book_requests()==1,'Repeated book acquisition detected')
        # Fresh owned process with the original provider stopped.
        with Session(args,out,'offline-restart',control,columns=48,rows=20,theme='dark',state=out/'dark-state') as s:
            waitSettled(s,lambda t:'CONTROL_READING_BODY' in t,'offline-reading')
            open_downloads(s,'offline-downloads')
            clickCaption(s,'[ Open ]')
            waitSettled(s,lambda t:'DOWNLOADED_READING_BODY_001' in t,'offline-local-open')
            result['offline_checks']=list(s.checks)
        require(len(list(downloads.glob('*.fb2')))==TOTAL,'Local copy count changed')
        result['registered_downloads']=TOTAL;result['passed']=True
        print(f'Passed {len(result["profiles"])} download profiles; '+str(sum(len(p['checks']) for p in result['profiles']))+' observations plus empty/offline checks.')
        return 0
    except Exception as error:
        result['error']=f'{type(error).__name__}: {error}';print(result['error'],file=sys.stderr);return 1
    finally:
        (out/'summary.json').write_text(json.dumps(result,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')


if __name__=='__main__':raise SystemExit(main())
