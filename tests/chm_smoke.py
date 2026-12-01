# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Check native CHM reading through an owned hidden Windows ConPTY or Linux PTY.

Run: python tests/chm_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Uses the committed original CHM sample. Checks SIXEL transport, navigation,
chapter links, notes, search, contents and persistent reading state. Requires Python3/Reader;
Windows optionally accepts an existing modern --conpty-dll for SIXEL transport.
Writes private state, VT/text snapshots and result.json in the new directory;
opens no desktop windows and changes no user state. Exit0 pass/help,1 failure,
2 invalid arguments. Transport observations do not verify physical pixels.
"""
import argparse
import json
import re
from pathlib import Path
import sys
sys.dont_write_bytecode = True
from native_smoke import contents_visible, synthetic_graphics_profile
from comic_smoke import Session
from native_smoke import require

F4 = b'\x1bOS'
F6 = b'\x1b[17~'
F9 = b'\x1b[20~'
BACK = b'\x1b[1;3D'
HOME = b'\x1b[H'
END = b'\x1b[F'
QUIT = b'\x11'


def reading_mark(text):
    from native_smoke import reading_mark as observe_mark
    return observe_mark(text) or (0, 0)


def snapshot(session, directory, name):
    (directory / (name + '.vt')).write_bytes(session.raw())
    (directory / (name + '.txt')).write_text(session.text(), encoding='utf-8')


def finish(session):
    session.send(QUIT)
    session.exit()
    require(not session.session.forced, 'CHM session required forced teardown')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built native Reader executable')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New directory for private state and captures')
    parser.add_argument('--conpty-dll', type=Path, help='Existing modern Windows ConPTY runtime DLL')
    args = parser.parse_args()
    require(args.exe.is_file(), 'Build Reader first')
    require(args.conpty_dll is None or args.conpty_dll.is_file(), 'ConPTY DLL does not exist')
    directory = args.evidence_dir.resolve()
    directory.mkdir(parents=True, exist_ok=False)
    book = Path(__file__).resolve().parents[1] / 'samples/format-original.chm'
    require(book.is_file(), 'Original CHM sample is missing')
    state = directory / 'state'
    command = [args.exe.resolve(), '--cell-size', '10x20', '--state-dir', state, book]
    checks = []
    try:
        with Session(command, args.conpty_dll) as session:
            session.wait(lambda text: 'Original native CHM' in text and 'Unicode text:' in text and reading_mark(text) == (1, 0),
                         'Native CHM opening text')
            snapshot(session, directory, 'initial')
            checks.append('native CHM initial topic and Unicode text use the shared reading view')
            session.send(F6 + b'\r')
            session.wait(lambda text: 'C++ code and a raster picture' in text and reading_mark(text) > (1, 0) and session.rasters() > 0,
                         'Native CHM chapter link and raster')
            snapshot(session, directory, 'chapter')
            session.send(BACK)
            session.wait(lambda text: 'Original native CHM' in text and reading_mark(text) == (1, 0), 'Chapter history return')
            checks.append('canonical chapter links preserve code presentation and SIXEL image transport')
            session.send(HOME + F6 + F6 + b'\r')
            session.wait(lambda text: 'Original unlisted note text.' in text and reading_mark(text) > (1, 0),
                         'Native CHM unlisted note reference')
            snapshot(session, directory, 'note')
            session.send(BACK)
            session.wait(lambda text: 'Original native CHM' in text and reading_mark(text) == (1, 0), 'Note history return')
            checks.append('unlisted note topics navigate and preserve return history')
            session.send(b'\x06')
            session.wait(lambda text: 'Clear' in text, 'CHM find bar')
            session.send('reading paragraph 30'.encode('utf-8'))
            session.wait(lambda text: 'reading paragraph 30' in text and bool(re.search(r'\b1\s+of\s+1\b', text)),
                         'Search native CHM paragraph')
            snapshot(session, directory, 'search')
            session.send(b'\x1b')
            session.wait(lambda text: 'Clear' not in text and reading_mark(text) == (1, 0), 'Search cancel restores origin')
            checks.append('native CHM participates in model-backed text search')
            session.send(F4)
            session.wait(lambda text: contents_visible(text) and 'Code chapter' in text, 'Native CHM authored contents')
            session.send(END + b'\r')
            session.wait(lambda text: 'Оригинальная глава' in text and reading_mark(text) > (1, 0),
                         'CHM authored heading destination')
            snapshot(session, directory, 'contents-destination')
            session.send(b'\x1b')
            session.resize(46, 18)
            session.wait(lambda text: reading_mark(text) > (1, 0), 'Compact CHM viewport')
            session.resize(90, 30)
            session.wait(lambda text: reading_mark(text) > (1, 0), 'Restored CHM viewport')
            saved_row = reading_mark(session.text())
            snapshot(session, directory, 'before-save')
            finish(session)
            checks.append('authored contents and compact/wide layouts keep a valid reading position')
        with Session(command, args.conpty_dll) as session:
            session.wait(lambda text: reading_mark(text) == saved_row and 'Original native CHM' not in text,
                         'Native CHM reading-position restore')
            snapshot(session, directory, 'restart')
            session.send(F9)
            session.wait(lambda text: 'Recent books' in text and '.chm' in text, 'Native CHM recent-book entry')
            snapshot(session, directory, 'recent')
            finish(session)
            checks.append('CHM reading position and recent-book identity survive restart')
        result = dict(passed=True, count=len(checks), checks=checks, physical_pixels_verified=False, host_capabilities=synthetic_graphics_profile())
    except Exception as error:
        if 'session' in locals():
            snapshot(session, directory, 'failure')
        (directory / 'result.json').write_text(json.dumps(dict(passed=False, checks=checks, error=repr(error)), indent=2) + '\n')
        raise
    (directory / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
