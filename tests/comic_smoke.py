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
import struct
import zipfile
import xml.etree.ElementTree as ET
sys.dont_write_bytecode = True
from native_smoke import rasters as sixel_frames, contents_visible, synthetic_graphics_profile
from reader_ui_smoke import openBook
if os.name == 'nt':
    from native_smoke import ConPty, require
else:
    from posix_smoke import PtyReader, require

def painted_colors(frame):
    """Resolve all painted SIXEL runs through the frame's RGB palette."""
    header = re.match(rb'\x1bP[0-9;]*q', frame)
    if not header or not frame.endswith(b'\x1b\\'):
        raise ValueError('Invalid SIXEL frame')
    payload = frame[header.end():-2]
    palette = {}
    selected = 0
    colors = set()
    index = 0
    while index < len(payload):
        char = payload[index]
        if char == 35:
            match = re.match(rb'#(\d+)(?:;2;(\d+);(\d+);(\d+))?', payload[index:])
            if not match:
                raise ValueError('Invalid SIXEL color command')
            selected = int(match[1])
            if match[2] is not None:
                rgb = tuple(int(match[n]) for n in (2, 3, 4))
                if any(value > 100 for value in rgb):
                    raise ValueError('Invalid SIXEL RGB value')
                palette[selected] = rgb
            index += len(match[0])
        elif char == 34:
            match = re.match(rb'"\d+;\d+;\d+;\d+', payload[index:])
            if not match:
                raise ValueError('Invalid SIXEL raster attributes')
            index += len(match[0])
        elif char == 33:
            match = re.match(rb'!(\d+)([?-~])', payload[index:])
            if not match or int(match[1]) == 0:
                raise ValueError('Invalid SIXEL repeat')
            if match[2] != b'?':
                if selected not in palette:
                    raise ValueError('Undefined SIXEL color')
                colors.add(palette[selected])
            index += len(match[0])
        elif 63 <= char <= 126:
            if char != 63:
                if selected not in palette:
                    raise ValueError('Undefined SIXEL color')
                colors.add(palette[selected])
            index += 1
        elif char in (10, 13, 36, 45):
            index += 1
        else:
            raise ValueError('Invalid SIXEL command')
    if not colors:
        raise ValueError('SIXEL frame contains no painted pixels')
    return colors


def green_bottom_ready(text, frames, before, page_marker):
    """Check the completed page and its most recent fully emitted raster."""
    if page_marker not in text or 'Loading' in text or len(frames) <= before:
        return False
    colors = painted_colors(frames[-1])
    return (0, 100, 0) in colors and (100, 0, 0) not in colors


def wait_green_bottom(session, before, evidence, label, description, page_marker):
    """Wait using the existing session timeout and retain output even on failure."""
    try:
        session.wait(lambda text: green_bottom_ready(text, sixel_frames(session.session), before, page_marker), description)
        frames = sixel_frames(session.session)
        colors = painted_colors(frames[-1])
        require(green_bottom_ready(session.text(), frames, before, page_marker),
                f'{description}: final colors {sorted(colors)}')
    finally:
        (evidence / (label + '.vt')).write_bytes(session.raw())
        frames = sixel_frames(session.session)
        if frames:
            (evidence / (label + '.sixel')).write_bytes(frames[-1])


def red_top_ready(text, frames, before, page_marker):
    """Check a fresh fit-width raster at the red top of the fixture."""
    if page_marker not in text or 'Loading' in text or 'fit-width 100%' not in text or len(frames) <= before:
        return False
    colors = painted_colors(frames[-1])
    return (100, 0, 0) in colors and (0, 100, 0) not in colors


def wait_red_top(session, before, evidence, label):
    """Wait for fit-width pixels with the normal timeout and retain diagnostics."""
    try:
        session.wait(lambda text: red_top_ready(text, sixel_frames(session.session), before, 'page 1/3'),
                     'Fit-width first page top')
        frames = sixel_frames(session.session)
        require(red_top_ready(session.text(), frames, before, 'page 1/3'),
                f'Fit-width top changed, colors: {sorted(painted_colors(frames[-1]))}')
    finally:
        (evidence / (label + '.vt')).write_bytes(session.raw())
        frames = sixel_frames(session.session)
        if frames:
            (evidence / (label + '.sixel')).write_bytes(frames[-1])


class Session:

    def __init__(self, command, dll, columns=90, rows=30):
        self.session = (
            ConPty(command, columns, rows, conpty_dll=dll) if os.name == 'nt' else PtyReader(command, columns=columns, rows=rows)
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

def saved_position(state):
    """Observe the current logical page at a rendered Contents input barrier."""
    entries = [p for p in state.rglob('*.xml') if p.name not in ('recent.xml', 'layout-selection.xml')]
    require(len(entries) == 1, 'Expected one private comic position at the input barrier')
    return ET.parse(entries[0]).getroot().attrib


def scroll_checks(exe, evidence, dll):
    """Original tall two-color pages expose top/bottom landing through SIXEL pixels."""
    width, height = 400, 1600
    stride = (width * 3 + 3) & ~3
    pixels = b''.join((b'\x00\xff\x00' if row < height // 2 else b'\x00\x00\xff') * width + b'\0' * (stride - width * 3)
                      for row in range(height))
    bmp = (b'BM' + struct.pack('<IHHI', 54 + len(pixels), 0, 0, 54) +
           struct.pack('<IiiHHIIiiII', 40, width, height, 1, 24, 0, len(pixels), 0, 0, 0, 0) + pixels)
    comic = evidence / 'original-scroll.cbz'
    with zipfile.ZipFile(comic, 'w', zipfile.ZIP_DEFLATED) as archive:
        for i in range(3):
            archive.writestr(f'{i + 1:02d}.bmp', bmp)
    checks = []
    boundary_state = evidence / 'scroll-boundary-state'
    command = [exe.resolve(), '--state-dir', boundary_state, '--cell-size', '10x20', comic]
    with Session(command, dll) as s:
        s.wait(lambda t: 'page 1/3' in t and s.rasters() > 0, 'Scroll fixture initial')
        before = s.rasters()
        s.send(b'\x1b[19~')
        wait_red_top(s, before, evidence, 'main-fit-top')
        s.send(b'\x1b[F')
        s.wait(lambda t: 'page 3/3' in t and 'Loading' not in t, 'Last page at its top')
        before = s.rasters()
        s.send(b'\x1b[A')
        wait_green_bottom(s, before, evidence, 'previous-bottom', 'Up crosses to previous page', 'page 2/3')
        before = s.rasters()
        s.send(b'\x1b[A')
        s.wait(lambda t: 'page 2/3' in t and s.rasters() > before, 'Further Up stays inside previous tall page')
        checks.append('backward scrolling enters previous bottom, then pans')
        s.send(b'\x1b[H')
        s.wait(lambda t: 'page 1/3' in t and 'Loading' not in t, 'First page reset')
        s.send(b'\x1b[6~')
        s.wait(lambda t: 'page 2/3' in t and 'Loading' not in t, 'Explicit page down enters top')
        before = s.rasters()
        s.send(b'\x1b[A')
        wait_green_bottom(s, before, evidence, 'first-page-bottom', 'Previous first page bottom', 'page 1/3')
        s.send(b'\x1b[B' * 10 + b'\x1bOS')
        s.wait(lambda t: contents_visible(t), 'Forward queued scroll barrier')
        require(saved_position(boundary_state)['page'] == '02.bmp', 'Queued Down events skipped the next tall page')
        checks.append('forward queued scrolling changes at most one tall page')
        s.send(b'\x1b')
        s.wait(lambda t: '| comic' in t, 'Dismiss page-list barrier')

        # The F4 contents frame is an input barrier after the complete key burst.
        s.send(b'\x1b[F' + b'\x1b[A' * 10 + b'\x1bOS')
        s.wait(lambda t: contents_visible(t), 'Queued scroll barrier')
        require(saved_position(boundary_state)['page'] != '01.bmp', 'Queued Up events skipped unprepared page geometry')
        checks.append('queued input never treats loading geometry as a page boundary')
        s.send(b'\x1b')
        s.wait(lambda t: '| comic' in t, 'Return before history check')
        s.send(b'\x1b[H')
        s.wait(lambda t: 'page 1/3' in t and 'Loading' not in t, 'History first-page reset')
        before = s.rasters()
        s.send(b'\x1b[F')
        s.wait(lambda t: 'page 3/3' in t and s.rasters() > before, 'History last-page ready')
        s.send(b'\x1b[A\x1bOS')
        s.wait(lambda t: contents_visible(t) and saved_position(boundary_state)['page'] == '02.bmp', 'Contents after backward crossing')
        s.send(b'\x1b[H\r')
        s.wait(lambda t: 'page 1/3' in t and '| comic' in t, 'Contents opens first page')
        before = s.rasters()
        s.send(b'\x1b[1;3D')
        wait_green_bottom(s, before, evidence, 'history-bottom', 'History restores backward-crossing position', 'page 2/3')
        checks.append('contents history preserves the deferred previous-page bottom')

        (evidence / 'scroll-boundaries.txt').write_text(s.text(), encoding='utf-8')
        (evidence / 'scroll-boundaries.vt').write_bytes(s.raw())
        s.send(b'\x11')
        s.exit()
    saved = [p for p in boundary_state.rglob('*.xml') if p.name != 'recent.xml']
    require(len(saved) == 1, 'Missing private history bookmark')
    position = ET.parse(saved[0]).getroot().attrib
    require(position['page'] == '02.bmp' and float(position['fraction']) == 1.0,
            'History return did not reach the exact previous-page bottom')
    for lines, expected in [(None, 20), (4, 80)]:
        state = evidence / ('wheel-default-state' if lines is None else 'wheel-custom-state')
        command = [exe.resolve(), '--cell-size', '10x20', '--state-dir', state]
        if lines is not None:
            command += ['--comic-wheel-lines', str(lines)]
        command.append(comic)
        with Session(command, dll) as s:
            s.wait(lambda t: 'page 1/3' in t and s.rasters() > 0, 'Wheel fixture initial')
            before = s.rasters()
            s.send(b'\x1b[19~')
            wait_red_top(s, before, evidence, 'wheel-fit-top-' + ('default' if lines is None else 'custom'))
            before = s.rasters()
            s.send(b'\x1b[<65;10;10M')
            s.wait(lambda t: 'page 1/3' in t and s.rasters() > before, 'One wheel notch pans')
            s.send(b'\x11')
            s.exit()
            (evidence / ('wheel-default.vt' if lines is None else 'wheel-custom.vt')).write_bytes(s.raw())
        saved = [p for p in state.rglob('*.xml') if p.name != 'recent.xml']
        require(len(saved) == 1 and int(ET.parse(saved[0]).getroot().attrib['pan_y']) == expected,
                'One wheel notch did not move the configured number of cell rows')
    checks.append('comic wheel defaults to one row and honors explicit distance')
    for name, columns, two_pages in [('single', 90, False), ('spread', 90, True), ('narrow', 50, True)]:
        burst_state = evidence / f'wheel-preparing-{name}-state'
        if two_pages:
            burst_state.mkdir()
            (burst_state / 'layout-selection.xml').write_text(
                '<reading-layout version="1" mode="two-pages"/>', encoding='utf-8')
        command = [exe.resolve(), '--cell-size', '10x20', '--state-dir', burst_state, comic]
        expected_page = 'pages 1-2/3' if two_pages and columns == 90 else 'page 1/3'
        with Session(command, dll, columns=columns) as s:
            s.wait(lambda t: expected_page in t and s.rasters() > 0, 'Burst initial page/layout')
            s.send(b'\x1b[19~')
            s.wait(lambda t: 'fit-width 100%' in t, 'Burst fit width')
            before = s.rasters()
            # One transport write dispatches a complete burst. The old code keeps
            # only its first row and discards the rest while geometry is unready.
            s.send(b'\x1b[B' + b'\x1b[<65;10;10M' * 4)
            s.wait(lambda t: expected_page in t and s.rasters() > before and
                   int(saved_position(burst_state).get('pan_y', '-1')) == 100,
                   'Queued whole-row burst reaches the exact accepted saved pan')
            s.send(b'\x1bOS')
            s.wait(contents_visible, 'Burst saved-position barrier')
            position = saved_position(burst_state)
            require(position['page'] == '01.bmp' and int(position['pan_y']) == 100,
                    f'Raster preparation dropped or duplicated whole wheel/key rows ({name})')
            (evidence / f'wheel-preparing-{name}.vt').write_bytes(s.raw())
            s.send(b'\x11')
            s.exit()
    checks.append('whole wheel/key burst survives preparing single/spread/narrow views with exact saved pan')
    return checks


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
        checks += scroll_checks(args.exe, evidence, args.conpty_dll)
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
            previous_payload = sixel_frames(s.session)[-1]
            previous_pan = int(saved_position(evidence / 'state')['pan_y'])
            s.send(b'\x1b[B')
            s.wait(
                lambda t: "page 2/3" in t and s.rasters() > previous
                    and sixel_frames(s.session)[-1] != previous_payload
                    and int(saved_position(evidence / 'state')['pan_y']) > previous_pan,
                "Vertical pan",
            )
            checks.append('pan and viewport crop')
            s.send(b'\x1bOS')
            s.wait(lambda t: contents_visible(t) and '01.png' in t and ('10.png' in t), 'Comic contents')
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
                before = len(s.raw())
                s.resize(tiny, 12)
                # Zero-width reading content need not emit a SIXEL frame. The native
                # session must still repaint/renegotiate and survive every resize.
                s.wait(lambda t: len(s.raw()) > before, 'Tiny comic viewport')
            checks.append('tiny viewports remain alive and clip raster ownership')
            s.resize(55, 20)
            s.wait(lambda t: 'page 1/3' in t, 'Comic resize')
            s.send(b'\x1bOQ')
            s.wait(lambda t: 'Menu / Tab focus' in t and 'Open book' in t, 'Compact comic commands')
            s.send(b'\x1bOQ')
            s.wait(lambda t: 'page 1/3' in t and 'Menu / Tab focus' not in t, 'Return to comic')
            checks.append('resize and command layout')
            openBook(s, samples / 'format-original.epub', 'Comic to EPUB file chooser')
            s.wait(lambda t: 'Spine first' in t and '| reading' in t, 'Switch to reflow EPUB')
            openBook(s, samples / 'comic-demo.cbz', 'EPUB to CBZ file chooser')
            s.wait(lambda t: 'page 1/3' in t and '125%' in t and '| comic' in t,
                   'Return to saved CBZ page and zoom')
            (evidence / 'interactive.txt').write_text(s.text(), encoding='utf-8')
            s.send(b'\x11')
            s.exit()
            (evidence / 'interactive.vt').write_bytes(s.raw())
            checks.append('file chooser switches CBZ to EPUB and back while restoring CBZ page and zoom')

        # Open-file mode accepts regular files. Folder reading is exercised by
        # its existing CLI argument in a fresh owned session, not by a dialog.
        folder_command = command[:-1] + [samples / 'comic-demo']
        with Session(folder_command, args.conpty_dll) as s:
            s.wait(lambda t: 'page 1/3' in t and s.rasters() > 0, 'CLI image folder initial page')
            previous = s.rasters()
            s.send(b'\x1b[6~')
            s.wait(lambda t: 'page 2/3' in t and s.rasters() > previous, 'Folder second page')
            s.send(b'+')
            s.wait(lambda t: '125%' in t, 'Folder zoom before persistence')
            (evidence / 'folder.txt').write_text(s.text(), encoding='utf-8')
            s.send(b'\x11')
            s.exit()
            (evidence / 'folder.vt').write_bytes(s.raw())
            checks.append('CLI image-folder reading preserves page 2 and zoom 125% for restart')
        cb7_command = [args.exe.resolve(), '--cell-size', '10x20', '--state-dir', evidence / 'cb7-state',
                       samples / 'comic-demo.cb7']
        with Session(cb7_command, args.conpty_dll) as s:
            s.wait(lambda t: 'page 1/3' in t and s.rasters() > 0, 'CB7 first image')
            previous = s.rasters()
            s.send(b'\x1b[6~')
            s.wait(lambda t: 'page 2/3' in t and s.rasters() > previous, 'CB7 solid second image')
            s.send(b'+')
            s.wait(lambda t: '125%' in t, 'CB7 source-resolution zoom')
            s.send(b'\x11')
            s.exit()
            (evidence / 'cb7.vt').write_bytes(s.raw())
        with Session(cb7_command, args.conpty_dll) as s:
            s.wait(lambda t: 'page 2/3' in t and '125%' in t and s.rasters() > 0, 'CB7 saved page and zoom')
            s.send(b'\x11')
            s.exit()
        checks.append('CB7 solid image decode, navigation, zoom and saved restart')
        with Session(folder_command, args.conpty_dll) as s:
            s.wait(lambda t: 'page 2/3' in t and '125%' in t and (s.rasters() > 0), 'Saved CLI folder page and zoom')
            s.send(b'\x11')
            s.exit()
            (evidence / 'restart.vt').write_bytes(s.raw())
            checks.append('CLI image-folder restart restores stable page and zoom with orderly cleanup')
        result = {'passed': True, 'count': len(checks), 'checks': checks, 'physical_rendering_verified': False,
                  'host_capabilities': synthetic_graphics_profile()}
    except Exception as error:
        if 's' in locals():
            (evidence / 'failure.txt').write_text(s.text(), encoding='utf-8')
            (evidence / 'failure.vt').write_bytes(s.raw())
        result = {'passed': False, 'error': repr(error),
                  'host_capabilities': synthetic_graphics_profile()}
        (evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
        raise
    (evidence / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps(result, indent=2))
if __name__ == '__main__':
    main()
