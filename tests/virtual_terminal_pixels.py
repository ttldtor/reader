# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Virtual terminal pixel check: run under xvfb-run, replay an owned VT capture in real xterm.
Inputs --source capture folder and new --out folder. --single captures only the first frame.
Writes original XWD/PNG pixels and provenance JSON; starts/closes only its own xterm.
No Reader rebuild, user terminal interaction or external network. Exit0pass/help,1failure,2args.
"""
import argparse, hashlib, json, os, re, select, struct, subprocess, sys, time, zlib
from pathlib import Path

def read(path):
    return json.loads(path.read_text(encoding='utf-8-sig'))

def wait_file(path, process, seconds=20):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if path.exists():
            return
        if process.poll() is not None:
            raise RuntimeError('Owned xterm exited before ' + path.name)
        time.sleep(0.02)
    raise TimeoutError(str(path))

def replay(folder):
    import tty
    tty.setraw(0)
    manifest = read(folder / 'frames.json')
    for i, frame in enumerate(manifest):
        if i and frame.get('resize'):
            sys.stdout.buffer.write(f"\x1b[8;{frame['rows']};{frame['columns']}t".encode())
        sys.stdout.buffer.write((folder / frame['payload']).read_bytes() + b'\x1b[6n')
        sys.stdout.buffer.flush()
        deadline = time.monotonic() + 8
        reply = b''
        while not re.search(b'\\x1b\\[\\d+;\\d+R', reply):
            if time.monotonic() > deadline:
                raise TimeoutError('xterm cursor-response fence')
            if select.select([0], [], [], 0.05)[0]:
                reply += os.read(0, 65536)
        (folder / f'ready-{i}').write_text('ready')
        deadline = time.monotonic() + 20
        while not (folder / f'ack-{i}').exists():
            if time.monotonic() > deadline:
                raise TimeoutError('parent screenshot acknowledgement')
            time.sleep(0.02)

def png_from_xwd(path):
    data = path.read_bytes()
    if len(data) < 100 or len(data) > 32 * 1024 * 1024:
        raise ValueError('Invalid XWD size')
    h = struct.unpack('>25I', data[:100])
    width, height = h[4:6]
    if not (0 < width <= 1280 and 0 < height <= 960):
        raise ValueError('Invalid XWD dimensions')
    if not (h[1] == 7 and h[2] == 2 and (h[11] == 32) and (h[13] == 4)):
        raise ValueError((h[1], h[2], h[11], h[13]))
    if not (h[14], h[15], h[16]) == (16711680, 65280, 255):
        raise ValueError('Terminal capture contract failed')
    start = h[0] + h[19] * 12
    stride = h[12]
    body = memoryview(data)[start:]
    order = 'little' if h[7] == 0 else 'big'
    scan = []
    for y in range(height):
        row = bytearray([0])
        for x in range(width):
            pixel = int.from_bytes(body[y * stride + x * 4:y * stride + x * 4 + 4], order)
            row.extend((pixel >> 16 & 255, pixel >> 8 & 255, pixel & 255, 255))
        scan.append(row)

    def chunk(kind, payload):
        return struct.pack('>I', len(payload)) + kind + payload + struct.pack('>I', zlib.crc32(kind + payload) & 4294967295)
    output = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 6, 0, 0, 0)) + chunk(b'IDAT', zlib.compress(b''.join(scan), 9)) + chunk(b'IEND', b'')
    path.with_suffix('.png').write_bytes(output)
    return {'width': width, 'height': height, 'png': path.with_suffix('.png').name, 'xwd_sha256': hashlib.sha256(data).hexdigest()}

def validate_events(events, raw_size):
    expected = [('resize', None), ('send', '1b5b42'), ('send', '1b5b42'), ('send', '1b5b42'), ('send', '1b5b48'), ('resize', None), ('send', '1b5b32317e')]
    if [(e.get('kind'), e.get('hex')) for e in events] != expected:
        raise ValueError('Unexpected action sequence')
    if (events[0].get('next_columns'), events[0].get('next_rows'), events[5].get('next_columns'), events[5].get('next_rows')) != (32, 24, 112, 40):
        raise ValueError('Unexpected resize sequence')
    expected_geometries = [(112, 40), *[(32, 24)] * 5, (112, 40)]
    previous = 0
    for index, event in enumerate(events):
        if (event.get('columns'), event.get('rows')) != expected_geometries[index]:
            raise ValueError('Unexpected recorded terminal geometry')
        offset = event.get('raw_offset')
        if not isinstance(offset, int) or not previous < offset <= raw_size:
            raise ValueError('Invalid capture offset')
        previous = offset

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, help='Directory containing retained VT, trace and capture identity.')
    parser.add_argument('--out', type=Path, help='New output directory for original frames and evidence.')
    parser.add_argument('--single', action='store_true', help='Capture only the first frame for diagnostics; not release qualification.')
    parser.add_argument('--theme', choices=['dark', 'light', 'auto'], help='Expected Reader page palette.')
    parser.add_argument('--expected-exe-sha256', help='Independently obtained executable SHA-256.')
    parser.add_argument('--expected-source-commit', help='Independently obtained full source commit.')
    parser.add_argument('--replay', type=Path, help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.replay:
        replay(args.replay)
        return
    if args.source is None or args.out is None or args.theme is None or (args.expected_exe_sha256 is None) or (args.expected_source_commit is None):
        parser.error('--source, --out, --theme, --expected-exe-sha256 and --expected-source-commit are required')
    source = args.source.resolve()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    identity = read(source / 'capture-identity.json')
    if identity.get('schema_version') != 1 or identity.get('executable_sha256') != args.expected_exe_sha256 or identity.get('source_commit') != args.expected_source_commit or (not re.fullmatch('[0-9a-f]{40}', args.expected_source_commit)) or (not re.fullmatch('[0-9a-f]{64}', args.expected_exe_sha256)):
        raise ValueError('Capture identity mismatch')
    raw = (source / 'session.vt').read_bytes()
    if len(raw) > 64 * 1024 * 1024:
        raise ValueError('Capture too large')
    if hashlib.sha256(raw).hexdigest() != identity.get('session_sha256') or hashlib.sha256((source / 'input-trace.jsonl').read_bytes()).hexdigest() != identity.get('input_trace_sha256'):
        raise ValueError('Capture hash mismatch')
    events = [read_line for line in (source / 'input-trace.jsonl').read_text().splitlines() if (read_line := json.loads(line))]
    validate_events(events, len(raw))
    frames = []
    begin = 0
    columns, rows = (events[0]['columns'], events[0]['rows'])
    resize = False
    for event in events:
        end = event['raw_offset']
        if not (begin < end <= len(raw) and 1 <= columns <= 128 and (1 <= rows <= 48)):
            raise ValueError('Invalid capture offset or geometry')
        payload = f'frame-{len(frames):02d}.vt'
        (out / payload).write_bytes(raw[begin:end])
        frames.append({'columns': columns, 'rows': rows, 'resize': resize, 'payload': payload, 'source_begin': begin, 'source_end': end})
        if args.single or event.get('hex') == '1b5b32317e':
            break
        begin = end
        resize = event['kind'] == 'resize'
        if resize:
            columns, rows = (event['next_columns'], event['next_rows'])
    if not args.single and (len(frames) != 7 or not frames[1]['resize'] or (not frames[-1]['resize'])):
        raise ValueError('Incomplete resize and scroll sequence')
    (out / 'frames.json').write_text(json.dumps(frames, indent=2) + '\n')
    env = {**os.environ, 'LC_ALL': 'C.UTF-8'}
    command = ['xterm', '-u8', '-b', '0', '-bw', '0', '-fn', '10x20', '-geometry', f"{frames[0]['columns']}x{frames[0]['rows']}+0+0", '-T', 'RDR-172-virtual-pixels', '-xrm', 'XTerm*decTerminalID: vt340', '-xrm', 'XTerm*numColorRegisters: 256', '-xrm', 'XTerm*privateColorRegisters: false', '-xrm', 'XTerm*sixelScrolling: false', '-xrm', 'XTerm*allowWindowOps: true', '-xrm', 'XTerm*cursorBlink: false', '-e', sys.executable, str(Path(__file__).resolve()), '--replay', str(out)]
    records = []
    with (out / 'xterm.log').open('wb') as log:
        process = subprocess.Popen(command, env=env, stderr=log)
        try:
            for i, frame in enumerate(frames):
                wait_file(out / f'ready-{i}', process)
                ids = subprocess.check_output(['xdotool', 'search', '--onlyvisible', '--pid', str(process.pid)], text=True, env=env, timeout=8).split()
                if not len(ids) == 1:
                    raise ValueError(ids)
                time.sleep(0.15)
                target = out / f'frame-{i:02d}.xwd'
                subprocess.run(['xwd', '-silent', '-nobdrs', '-id', ids[0], '-out', str(target)], env=env, check=True, timeout=8)
                item = png_from_xwd(target)
                if not (item['width'], item['height']) == (frame['columns'] * 10, frame['rows'] * 20):
                    raise ValueError(item)
                records.append({**frame, **item})
                (out / f'ack-{i}').write_text('captured')
            process.wait(timeout=5)
            if not process.returncode == 0:
                raise ValueError(process.returncode)
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait(timeout=5)
    record = {'terminal': subprocess.check_output(['xterm', '-version'], text=True, timeout=8).strip(), 'capture': 'native XGetImage through xwd; no synthesized text or SIXEL rendering', 'source': str(source), 'vt_sha256': hashlib.sha256(raw).hexdigest(), 'frames': records, 'windows_terminal_qualified': False}
    record['capture_identity'] = identity
    record['theme'] = args.theme
    record['qualification'] = not args.single
    audit(out, record, args.theme)
    (out / 'result.json').write_text(json.dumps(record, indent=2) + '\n')
    print(json.dumps({'terminal': record['terminal'], 'frames': len(records), 'out': str(out)}, indent=2))

def png(data):
    pos = 8
    compressed = []
    width = height = None
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        raise ValueError('Invalid PNG')
    while pos < len(data):
        size = int.from_bytes(data[pos:pos + 4], 'big')
        kind = data[pos + 4:pos + 8]
        chunk = data[pos + 8:pos + 8 + size]
        if pos + size + 12 > len(data):
            raise ValueError('Truncated PNG')
        if kind == b'IHDR':
            width, height, depth, color, *_ = struct.unpack('>IIBBBBB', chunk)
            if (depth, color) != (8, 6) or not (0 < width <= 4096 and 0 < height <= 4096):
                raise ValueError('Invalid PNG dimensions')
        if kind == b'IDAT':
            compressed.append(chunk)
        pos += size + 12
    if width is None or height is None:
        raise ValueError('Missing PNG header')
    stride = width * 4 + 1
    decompressor = zlib.decompressobj()
    raw = decompressor.decompress(b''.join(compressed), stride * height + 1)
    if decompressor.unconsumed_tail or not decompressor.eof:
        raise ValueError('Oversized or incomplete PNG')
    if len(raw) != stride * height or any((raw[y * stride] != 0 for y in range(height))):
        raise ValueError('Invalid PNG rows')
    return (width, height, b''.join((raw[y * stride + 1:(y + 1) * stride] for y in range(height))))

def check_probes(probes, mismatches, painted, painted_matches, contrast):
    if not probes or mismatches or (not painted) or (painted_matches != painted) or (not contrast):
        raise ValueError(f'Background pixel failure: {probes} probes, {mismatches} mismatches')

def audit(folder, record, theme):
    from native_graphics_smoke import decode
    bg = bytes({'dark': [46, 52, 64], 'light': [239, 241, 245], 'auto': [40, 44, 52]}[theme])
    for frame in record['frames']:
        matches = list(re.finditer(b'\\x1bP[0-9;]*q(.*?)\\x1b\\\\', (folder / frame['payload']).read_bytes(), re.S))
        if not matches:
            raise ValueError('Missing SIXEL')
        decoded = decode(matches[-1][1])
        mw, mh, mask = png(decoded[2])
        left, top, right, bottom = decoded[4]
        width, height, screen = png((folder / frame['png']).read_bytes())
        probes = bad = painted = painted_matches = contrast = 0
        for y in range(top, min(bottom, mh, height)):
            for x in range(left, min(right, mw, width)):
                if mask[(y * mw + x) * 4 + 3] == 0:
                    probes += 1
                    bad += screen[(y * width + x) * 4:(y * width + x) * 4 + 3] != bg
                else:
                    expected = mask[(y * mw + x) * 4:(y * mw + x) * 4 + 3]
                    actual = screen[(y * width + x) * 4:(y * width + x) * 4 + 3]
                    painted += 1
                    if all((abs(a - b) <= 2 for a, b in zip(expected, actual))):
                        painted_matches += 1
                        if actual != bg:
                            contrast += 1
        check_probes(probes, bad, painted, painted_matches, contrast)
        frame['background_probes'] = probes
        frame['background_mismatches'] = bad
        frame['painted_probes'] = painted
        frame['painted_matches'] = painted_matches
        frame['contrasting_matches'] = contrast
if __name__ == '__main__':
    main()
