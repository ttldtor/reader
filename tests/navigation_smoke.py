# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Owned terminal navigation checks, no desktop windows or user state.
Run: python tests/navigation_smoke.py --exe BUILD/reader --evidence-dir NEW_DIR.
Requires Python3 and Reader; Windows can use --conpty-dll. Writes VT/text/color
snapshots and a JSON result. Exit0 success/help,1 check failure,2 usage error.
"""
import argparse
import json
import xml.etree.ElementTree as ET
from pathlib import Path
from comic_smoke import Session
from native_smoke import Screen, require

PAPER = (46, 52, 64)
TEXT = (216, 222, 233)
HIGHLIGHT = (136, 192, 208)

class ColorRow(list):
    def __init__(self, values, screen):
        super().__init__(values)
        self.screen = screen
        self.colors = [(screen.fg, screen.bg)] * len(self)

    def __setitem__(self, key, value):
        super().__setitem__(key, value)
        if isinstance(key, slice):
            self.colors[key] = [(self.screen.fg, self.screen.bg)] * len(value)
        else:
            self.colors[key] = (self.screen.fg, self.screen.bg)

class ColorScreen(Screen):
    def __init__(self, columns, rows):
        self.fg, self.bg = TEXT, PAPER
        super().__init__(columns, rows)

    @property
    def grid(self):
        return self._grid

    @grid.setter
    def grid(self, rows):
        self._grid = [ColorRow(row, self) for row in rows]

    def csi(self, sequence):
        if sequence.endswith('m'):
            values = [int(v or 0) for v in sequence[:-1].split(';')]
            i = 0
            while i < len(values):
                value = values[i]
                if value == 0:
                    self.fg, self.bg = TEXT, PAPER
                elif value in (38, 48) and i+4 < len(values) and values[i+1] == 2:
                    color = tuple(values[i+2:i+5])
                    if value == 38:
                        self.fg = color
                    else:
                        self.bg = color
                    i += 4
                elif value == 39:
                    self.fg = TEXT
                elif value == 49:
                    self.bg = PAPER
                i += 1
        super().csi(sequence)

def capture(session, directory, name, columns, rows):
    screen = ColorScreen(columns, rows)
    screen.feed(session.raw())
    data = dict(columns=columns, rows=rows, text=[str(''.join(row)) for row in screen.grid],
                colors=[[dict(fg=fg,bg=bg) for fg,bg in row.colors] for row in screen.grid])
    (directory/(name+'.json')).write_text(json.dumps(data,indent=2),encoding='utf-8')
    (directory/(name+'.txt')).write_text(screen.text(),encoding='utf-8')
    (directory/(name+'.vt')).write_bytes(session.raw())
    return screen

def highlighted(screen, title):
    for row in screen.grid:
        text = ''.join(row)
        if title in text:
            start = text.index('>')
            end = text.find('│', start)
            require(end > start, 'Selected row is not bounded by the frame')
            require(all(fg == PAPER and bg == HIGHLIGHT for fg,bg in row.colors[start:end]),
                    'Selection does not fill the complete row with contrasting colors')
            return
    raise AssertionError('Selected marker/title missing: '+title)

def main():
    parser = argparse.ArgumentParser(description=__doc__,formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--exe',type=Path,required=True)
    parser.add_argument('--evidence-dir',type=Path,required=True)
    parser.add_argument('--conpty-dll',type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    ev = args.evidence_dir.resolve()
    ev.mkdir(parents=True,exist_ok=False)
    state = ev/'state'
    book = ev/'7f31a94b.fb2'
    book.write_text('<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0"><description><title-info><book-title>Original recent title</book-title></title-info></description><body><section><p>Recent book body.</p></section></body></FictionBook>',encoding='utf-8')
    checks = []
    base = [args.exe.resolve(),'--cell-size','10x20','--state-dir',state]
    try:
        with Session(base+[root/'samples/comic-demo.cb7'],args.conpty_dll) as s:
            s.resize(130,32)
            s.wait(lambda t:'page 1/3' in t and s.rasters()>0,'Initial comic')
            s.send(b'\x1bOS')
            s.wait(lambda t:'Contents / F2 commands' in t and '> 1 01.png' in t,'Contents selection')
            highlighted(capture(s,ev,'contents-wide',130,32),'> 1 01.png')
            s.send(b'\x1b[B')
            s.wait(lambda t:'> 2 02.png' in t,'Move contents selection')
            s.send(b'\t')
            s.wait(lambda t:'page 1/3' in t,'Return focus without following')
            highlighted(capture(s,ev,'contents-inactive',130,32),'> 2 02.png')
            checks.append('full-row contrasting selected marker survives loss of focus')
            s.send(b'\x1bOQ')
            s.wait(lambda t:'Commands / Tab focus' in t and 'Contents / F2 commands' not in t,'F2 commands from contents')
            require('page 1/3' in s.text(),'Leaving contents changed the comic page')
            checks.append('F2 leaves contents without activating a chapter')
            s.resize(68,24)
            s.send(b'\x1bOS')
            s.wait(lambda t:'contents' in t and '> 2 02.png' in t,'Compact contents')
            highlighted(capture(s,ev,'contents-compact',68,24),'> 2 02.png')
            s.send(b'\x1bOQ')
            s.wait(lambda t:'Commands / Tab focus' in t,'Compact commands return')
            checks.append('compact contents highlight and commands return')
            s.send(b'\x0f\x01'+str(book).encode()+b'\r')
            s.wait(lambda t:'Recent book body.' in t,'Open text book')
            s.send(b'\x1b[20~')
            s.wait(lambda t:'Recent books / F2' in t and 'Original recent title' in t,'Recent books F9')
            capture(s,ev,'recent-compact',68,24)
            s.resize(130,32)
            s.wait(lambda t:'Original recent title' in t and 'Recent books / F2' in t,'Wide recent list')
            highlighted(capture(s,ev,'recent-wide',130,32),'> Original recent title')
            for columns in (4,12,38):
                before = s.raw().count(b'\x1b[?2026l')
                s.resize(columns,14)
                s.wait(lambda t:s.raw().count(b'\x1b[?2026l')>before,'Recent tiny resize remains alive')
            s.resize(68,24)
            s.wait(lambda t:'Original recent title' in t,'Recent restored after tiny resize')
            checks.append('recent list keeps selection and stays alive across wide/tiny/compact resize')
            require('comic-demo.cb7' in s.text(),'Previous comic missing from recent list')
            s.send(b'\x1b[B')
            s.wait(lambda t:'> comic-demo.cb7' in t,'Visible recent selection moves')
            highlighted(capture(s,ev,'recent-selected',68,24),'> comic-demo.cb7')
            s.send(b'\r')
            s.wait(lambda t:'page 1/3' in t and s.rasters()>0,'Open previous comic from history')
            checks.append('metadata titles and recent open across text/comic formats')
            s.send(b'\x1b[20~')
            s.wait(lambda t:'Recent books / F2' in t,'Recent reopened')
            s.send(b'\x1bOQ')
            s.wait(lambda t:'Commands / Tab focus' in t,'Recent to commands')
            checks.append('recent list returns to commands without opening a book')
            s.send(b'\x11');s.exit()
        with Session(base+[root/'samples/comic-demo.cb7'],args.conpty_dll) as s:
            s.wait(lambda t:'page 1/3' in t,'Restart')
            s.send(b'\x1b[20~')
            s.wait(lambda t:'Original recent title' in t,'Persisted recent list')
            book.unlink()
            s.send(b'\x1b[B\r')
            s.wait(lambda t:'Cannot' in t or 'missing' in t.lower(),'Missing recent file error')
            require('Recent books / F2' in s.text(),'Missing file dismissed the list')
            s.send(b'\x1b')
            s.wait(lambda t:'page 1/3' in t,'Missing book failure preserves current comic')
            s.send(b'\x11');s.exit()
            checks.append('persistent list; missing file preserves current book and recoverable navigation')
        before = (state/'recent.xml').read_bytes()
        with Session([args.exe.resolve(),'--cell-size','10x20','--no-state','--state-dir',state,root/'samples/comic-demo.cb7'],args.conpty_dll) as s:
            s.wait(lambda t:'page 1/3' in t,'No-state reading')
            s.send(b'\x1b[20~')
            s.wait(lambda t:'page 1/3' in t,'No-state recent shortcut harmless')
            require('Recent books / F2' not in s.text(),'No-state exposed persistent history')
            s.send(b'\x11');s.exit()
        require((state/'recent.xml').read_bytes()==before,'No-state changed history')
        checks.append('no-state leaves recent history untouched')
        result = dict(passed=True,count=len(checks),checks=checks,physical_pixels_verified=False)
    except Exception as error:
        if 's' in locals():
            (ev/'failure.txt').write_text(s.text(),encoding='utf-8')
            (ev/'failure.vt').write_bytes(s.raw())
        (ev/'result.json').write_text(json.dumps(dict(passed=False,error=repr(error)),indent=2))
        raise
    (ev/'result.json').write_text(json.dumps(result,indent=2))
    print(json.dumps(result,indent=2))

if __name__ == '__main__':
    main()
