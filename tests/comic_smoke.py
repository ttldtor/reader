# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Headless comic interaction checks for Windows ConPTY or Linux PTY.
Run: python tests/comic_smoke.py --exe BUILD/reader --evidence-dir NEW_DIRECTORY.
Creates original local fixtures/state and only owned child processes; opens no GUI.
Requires Python3 and built Reader; Windows SIXEL checks may need --conpty-dll.
Exit codes: 0 pass/help, 1 assertion/runtime failure, 2 invalid CLI arguments.
The evidence directory must not exist. Physical pixels and smooth scrolling are not verified.
"""
from __future__ import annotations
import argparse
import json
import os
from pathlib import Path
import re
import sys
sys.dont_write_bytecode = True
if os.name == 'nt':
    from native_smoke import ConPty, require
else:
    from posix_smoke import PtyReader, require

class Session:

    def __init__(self, command, dll):
        self.session = (
            ConPty(command, 90, 30, conpty_dll=dll) if os.name == 'nt' else PtyReader(command, columns=90, rows=30)
        )

    def __enter__(self):
        return self

    def __exit__(self, *unused):
        self.session.close()

    def send(self, data):
        self.session.send(data)

    def wait(self, predicate, message):
        self.session.wait(predicate, message)
        self.session.settle()
        require(self.alive(), message + ': Reader unexpectedly exited')
        return self.text()

    def alive(self):
        return self.session.alive() if os.name == 'nt' else self.session.process.poll() is None

    def text(self):
        return self.session.text() if os.name == 'nt' else self.session.screen.text()

    def raw(self):
        return bytes(self.session.raw)

    def resize(self, columns, rows):
        self.session.resize(columns, rows)

    def exit(self):
        result = self.session.exit()
        require(result == 0 if os.name == 'nt' else self.session.process.returncode == 0, 'Comic Reader exit')

    def rasters(self):
        return len(re.findall(b'\\x1bP[0-9;]*q.*?\\x1b\\\\', self.raw(), re.DOTALL))

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe', type=Path, required=True, help='Built native Reader executable')
    parser.add_argument('--evidence-dir', type=Path, required=True, help='New private result/state directory')
    parser.add_argument(
        '--conpty-dll', type=Path,
        help='Existing modern Windows ConPTY DLL; omitted uses system runtime',
    )
    args = parser.parse_args()
    require(args.exe.is_file(), 'Build Reader first')
    evidence = args.evidence_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=False)
    samples = Path(__file__).resolve().parents[1] / 'samples'
    command = [
        args.exe.resolve(), "--cell-size", "10x20",
        "--state-dir", evidence / "state", samples / "comic-demo.cbz",
    ]
    checks = []
    try:
        with Session(command, args.conpty_dll) as s:
            s.wait(lambda t: 'page 1/3' in t and s.rasters() > 0, 'Initial lazy comic page')
            checks.append('CBZ page and complete SIXEL')
            previous = s.rasters()
            s.send(b'\x1b[6~')
            s.wait(lambda t: 'page 2/3' in t and s.rasters() > previous, 'Next comic page')
            previous = s.rasters()
            s.send(b'\x1b[6~')
            s.wait(lambda t: 'page 3/3' in t and s.rasters() > previous, 'Last comic page')
            checks.append('natural order and page navigation')
            s.send(b'\x1b[5~')
            s.wait(lambda t: 'page 2/3' in t, 'Previous page')
            s.send(b'\x1b[19~')
            s.wait(lambda t: 'page 2/3' in t and 'fit-width 100%' in t, 'Fit width')
            previous = s.rasters()
            s.send(b'+')
            s.wait(lambda t: '125%' in t and s.rasters() > previous, 'Comic zoom')
            checks.append('fit and source-resolution zoom')
            previous = s.rasters()
            previous_frame = s.raw().count(b'\x1b[?2026l')
            s.send(b'\x1b[B')
            s.wait(
                lambda t: "page 2/3" in t and s.rasters() > previous
                    and s.raw().count(b"\x1b[?2026l") > previous_frame,
                "Vertical pan",
            )
            checks.append('pan and viewport crop')
            s.send(b'\x1bOS')
            s.wait(lambda t: 'contents' in t and '01.png' in t and ('10.png' in t), 'Comic contents')
            contents_text = s.text()
            require(
                contents_text.index("01.png") < contents_text.index("02.png")
                    < contents_text.index("10.png"),
                "Natural page order in contents",
            )
            s.send(b'\x1b[H\r')
            s.wait(lambda t: 'page 1/3' in t and '| comic' in t, 'Page list follow')
            checks.append('page list and stable page selection')
            for tiny in (4, 5, 6, 8, 12, 20):
                before = s.raw().count(b'\x1b[?2026l')
                s.resize(tiny, 12)
                s.wait(lambda t: s.raw().count(b'\x1b[?2026l') > before, 'Tiny comic viewport')
            checks.append('tiny viewports remain alive and clip raster ownership')
            s.resize(55, 20)
            s.wait(lambda t: 'page 1/3' in t, 'Comic resize')
            s.send(b'\x1bOQ')
            s.wait(lambda t: 'Commands / Tab focus' in t and 'Open book' in t, 'Compact comic commands')
            s.send(b'\x1bOQ')
            s.wait(lambda t: 'page 1/3' in t and 'Commands / Tab focus' not in t, 'Return to comic')
            checks.append('resize and command layout')
            s.send(b'\x0f\x01' + str(samples / 'format-original.epub').encode() + b'\r')
            s.wait(lambda t: 'Spine first' in t and '| reading' in t, 'Switch to reflow EPUB')
            s.send(b'\x0f\x01' + str(samples / 'comic-demo').encode() + b'\r')
            s.wait(lambda t: 'page 1/3' in t, 'Open image folder')
            previous = s.rasters()
            s.send(b'\x1b[6~')
            s.wait(lambda t: 'page 2/3' in t and s.rasters() > previous, 'Folder second page')
            s.send(b'+')
            s.wait(lambda t: '125%' in t, 'Folder zoom before persistence')
            (evidence / 'interactive.txt').write_text(s.text(), encoding='utf-8')
            s.send(b'\x11')
            s.exit()
            (evidence / 'interactive.vt').write_bytes(s.raw())
            checks.append('EPUB switching and folder reading')
        command[-1] = samples / 'comic-demo'
        with Session(command, args.conpty_dll) as s:
            s.wait(lambda t: 'page 2/3' in t and '125%' in t and (s.rasters() > 0), 'Saved comic page and zoom')
            s.send(b'\x11')
            s.exit()
            (evidence / 'restart.vt').write_bytes(s.raw())
            checks.append('saved stable page and zoom with orderly cleanup')
        result = {'passed': True, 'count': len(checks), 'checks': checks, 'physical_rendering_verified': False}
    except Exception as error:
        if 's' in locals():
            (evidence / 'failure.txt').write_text(s.text(), encoding='utf-8')
            (evidence / 'failure.vt').write_bytes(s.raw())
        result = {'passed': False, 'error': repr(error)}
        (evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
        raise
    (evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))
if __name__ == '__main__':
    main()
