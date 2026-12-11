# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Owned POSIX PTY checks: python3 tests/posix_smoke.py --exe build/linux-debug/reader.

Requires Linux, Python 3 and a built Reader. Creates only owned PTYs/process
groups and private fixtures under a new evidence directory; never opens a GUI.
Emulates explicit SIXEL/DECSDM/cell replies and records VT bytes/text, not physical pixels.
Exit: 0 passed/help, 1 assertion/runtime failure, 2 invalid command arguments.
"""
from __future__ import annotations

import argparse
import errno
import fcntl
import json
import os
from pathlib import Path
import pty
import re
import select
import signal
import struct
import subprocess
import sys
import termios
import time

sys.dont_write_bytecode = True
from native_smoke import Screen, fixture, reading_mark, require, contents_visible, synthetic_graphics_profile


class PtyReader:
    """One owned PTY with explicit synthetic terminal capabilities.

    native_prefix precedes the first mode reply. native_suffix follows the last
    native coordinate-mode reply (1016), before the SDK graphics probe begins.
    query_prefix/query_suffix surround CSI16t replies. These hooks model split
    input and paste state across the real startup phases without a second reader.
    save() records exact queries/replies, exit status and verified restoration.
    """
    MAX_CAPTURE = 64 * 1024 * 1024

    def __init__(self, command, *, columns=90, rows=30, geometry=True,
                 query_prefix=b"", query_suffix=b"", native_prefix=b"", native_suffix=b"",
                 mode_replies=True, environment=None, default_colors=None):
        self.master, self.slave = pty.openpty()
        self.columns, self.rows = columns, rows
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))
        self.before_modes = termios.tcgetattr(self.slave)
        self.before_flags = fcntl.fcntl(self.slave, fcntl.F_GETFL)
        self.screen = Screen(columns, rows)
        self.raw = bytearray()
        self.last_output = time.monotonic()
        self.geometry = geometry
        self.query_prefix, self.query_suffix, self.native_prefix = query_prefix, query_suffix, native_prefix
        self.native_suffix = native_suffix
        self.wire = []
        self.termios_restored = self.fd_flags_restored = None
        self.mode_replies = mode_replies
        self.replied = set()
        self.query_count = 0
        self.default_colors = default_colors or {}
        self.color_queries = {10: 0, 11: 0}
        self.native_count = 0
        self.closed = False
        self.forced = False
        try:
            self.process = subprocess.Popen([str(x) for x in command], stdin=self.slave,
                stdout=self.slave, stderr=self.slave, start_new_session=True,
                env=environment or os.environ.copy(), close_fds=True)
        except BaseException:
            os.close(self.master)
            os.close(self.slave)
            raise
        os.set_blocking(self.master, False)

    def send(self, data):
        deadline = time.monotonic() + 2
        while data:
            require(time.monotonic() < deadline, "Owned PTY input write timed out")
            _, writable, _ = select.select([], [self.master], [], 0.05)
            if writable:
                try:
                    count = os.write(self.master, data)
                    data = data[count:]
                except BlockingIOError:
                    pass

    def pump(self, timeout=0.05):
        readable, _, _ = select.select([self.master], [], [], timeout)
        if not readable:
            return
        try:
            data = os.read(self.master, 65536)
        except OSError as error:
            if error.errno in (errno.EIO, errno.EAGAIN):
                return
            raise
        if not data:
            return
        require(len(self.raw) + len(data) <= self.MAX_CAPTURE, "Owned PTY capture limit exceeded")
        self.raw.extend(data)
        self.last_output = time.monotonic()
        self.screen.feed(data)
        # Query positions remain absolute in the append-only bounded capture.
        for match in re.finditer(rb"\x1b\[(?:16t|c|\?([0-9]+)\$p)", self.raw):
            if match.start() in self.replied:
                continue
            self.replied.add(match.start())
            self.wire.append({"query_offset": match.start(), "query_hex": match.group(0).hex()})
            if match.group(0) == b"\x1b[c":
                # Explicit synthetic DA1: this harness models a SIXEL-capable terminal.
                response = b"\x1b[?62;4;6;22c"
                self.wire[-1]["reply_hex"] = response.hex()
                self.send(response)
            elif match.group(1) is None:
                self.query_count += 1
                if self.geometry:
                    response = self.query_prefix + b"\x1b[6;20;10t" + self.query_suffix
                    self.wire[-1]["reply_hex"] = response.hex()
                    self.send(response)
            else:
                self.native_count += 1
                prefix, self.native_prefix = self.native_prefix, b""
                response = prefix + (b"\x1b[?" + match.group(1) + b";2$y" if self.mode_replies else b"")
                # Current native preflight ends with the extended SGR-coordinate
                # query. Append user input after that reply, before graphics setup.
                if match.group(1) == b"1016":
                    response += self.native_suffix
                    self.native_suffix = b""
                self.wire[-1]["reply_hex"] = response.hex()
                self.send(response)

        for match in re.finditer(rb"\x1b\](10|11);\?(?:\x07|\x1b\\)", self.raw):
            if match.start() in self.replied:
                continue
            self.replied.add(match.start())
            selector = int(match.group(1))
            self.color_queries[selector] += 1
            response = self.default_colors.get(selector, b"")
            self.wire.append({"query_offset": match.start(), "query_hex": match.group(0).hex(),
                              "reply_hex": response.hex()})
            if response:
                self.send(response)

    def wait(self, predicate, message, timeout=8):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            self.pump()
            text = self.screen.text()
            if predicate(text):
                return text
            require(self.process.poll() is None, message + ": Reader exited early\n" + text)
        raise AssertionError(message + ": timed out\n" + self.screen.text())

    def settle(self):
        # Call only after observing a new output predicate for the requested action.
        deadline = time.monotonic() + 3
        while time.monotonic() < deadline:
            self.pump()
            if time.monotonic() - self.last_output > 0.15:
                return
        raise AssertionError("Owned PTY output did not settle")

    def resize(self, columns, rows):
        self.columns, self.rows = columns, rows
        self.screen.resize(columns, rows)
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, columns, 0, 0))

    def exit(self, expected=0):
        deadline = time.monotonic() + 6
        while self.process.poll() is None and time.monotonic() < deadline:
            self.pump()
        require(self.process.poll() is not None, "Owned Reader did not exit")
        for _ in range(4):
            self.pump(0.02)
        require(self.process.returncode == expected,
                f"Reader exit {self.process.returncode}, expected {expected}\n{self.screen.text()}")
        self.termios_restored = termios.tcgetattr(self.slave) == self.before_modes
        self.fd_flags_restored = fcntl.fcntl(self.slave, fcntl.F_GETFL) == self.before_flags
        require(self.termios_restored, "Terminal termios was not restored")
        require(self.fd_flags_restored, "Terminal fd flags were not restored")

    def save(self, directory, name):
        (directory / (name + ".vt")).write_bytes(self.raw)
        (directory / (name + ".txt")).write_text(self.screen.text(), encoding="utf-8")
        (directory / (name + ".session.json")).write_text(json.dumps({
            "wire": self.wire, "exit_code": self.process.poll(), "forced_cleanup": self.forced,
            "termios_restored": self.termios_restored, "fd_flags_restored": self.fd_flags_restored,
            "alternate_entered": self.screen.alt_enter, "alternate_left": self.screen.alt_leave,
        }, indent=2) + "\n", encoding="utf-8")

    def close(self):
        if self.closed:
            return
        self.closed = True
        if self.process.poll() is None:
            self.forced = True
            os.killpg(self.process.pid, signal.SIGKILL)
            self.process.wait(timeout=3)
        os.close(self.master)
        os.close(self.slave)

    def __enter__(self):
        return self

    def __exit__(self, error_type, error, traceback):
        self.close()
        if error is not None and getattr(self, "evidence", None):
            self.save(self.evidence, f"failure-{self.process.pid}")


def run(exe, evidence):
    PtyReader.evidence = evidence
    book = evidence / "owned-book.fb2"
    second = evidence / "другая книга.fb2"
    fixture(book)
    second.write_text(book.read_text(encoding="utf-8").replace("Headless smoke book", "SECOND BOOK TITLE")
                      .replace("BEGIN READING TEXT", "SECOND BOOK BEGIN"), encoding="utf-8")
    state = evidence / "state"
    checks = []
    command = [exe, "--state-dir", state, book]
    with PtyReader(command) as session:
        initial = session.wait(lambda text: "BEGIN READING TEXT" in text and reading_mark(text) == (1, 0), "initial reading")
        session.settle()
        require(session.query_count == 1, "Expected one automatic graphic cell query")
        require(session.native_count >= 4, "Native POSIX mouse setup queries were not answered")
        baseline_raster = re.search(rb"\x1bP[0-9;]*q.*?\x1b\\", session.raw, re.DOTALL)
        require(baseline_raster, "No complete SIXEL transaction")
        baseline_raster = baseline_raster.group(0)
        checks += ["automatic CSI16t geometry", "managed mouse startup", "complete SIXEL output"]
        session.send(b"\x1b[6~")
        session.wait(lambda text: reading_mark(text) is not None and reading_mark(text) > (1, 0), "PageDown")
        session.send(b"\x1b[H")
        session.wait(lambda text: reading_mark(text) == (1, 0) and "BEGIN READING TEXT" in text, "Home")
        checks.append("paging and Home")
        session.send(b"\x1bOS")
        session.wait(lambda text: contents_visible(text) and "SMOKE CHAPTER TWO" in text, "contents")
        session.send(b"\x1b[B\r")
        session.wait(lambda text: "SECOND CHAPTER TARGET" in text and "| reading" in text, "contents follow")
        checks.append("contents jump")
        session.send(b"\x1b[H")
        session.wait(lambda text: reading_mark(text) == (1, 0) and "NOTE-LINK" in text, "Home before link")
        session.send(b"\x1b[17~\r")
        session.wait(lambda text: "FOOTNOTE TARGET ORIGINAL TEXT" in text and reading_mark(text) > (1, 0), "footnote")
        session.send(b"\x1b[1;3D")
        session.wait(lambda text: reading_mark(text) == (1, 0) and "BEGIN READING TEXT" in text, "footnote back")
        checks.append("footnote and history")
        session.send(b"\x1b[<65;20;15M")
        session.wait(lambda text: reading_mark(text) is not None and reading_mark(text) > (1, 0), "SGR mouse wheel")
        checks.append("SGR wheel")
        session.resize(55, 20)
        session.wait(lambda text: reading_mark(text) is not None, "portrait resize")
        session.send(b"\x1bOQ")
        session.wait(lambda text: "Commands / Tab focus" in text and "Open book" in text, "F2 narrow commands")
        session.send(b"\x1bOQ")
        session.wait(lambda text: reading_mark(text) is not None and "Commands / Tab focus" not in text, "F2 reading")
        checks.append("resize and compact commands")
        before_save_row = reading_mark(session.screen.text())
        session.send(b"\x1b[6~")
        saved = session.wait(lambda text: reading_mark(text) is not None and reading_mark(text) > before_save_row,
                             "scroll before save")
        session.send(b"\x1b[21~")
        session.exit()
        require(session.screen.alt_enter and session.screen.alt_leave, "Alternate screen was not restored")
        require(b"\x1b[?1005l" in session.raw and b"\x1b[?9;1000;1001;1002;1003r" in session.raw,
                "Managed POSIX mouse restoration was not emitted")
        session.save(evidence, "interactive")
        checks.append("termios fd mouse and alternate-screen restoration")
    require(list(state.glob("*.xml")), "Reading state was not saved")
    with PtyReader([exe, "--cell-size", "10x20", "--state-dir", state, book], columns=55, rows=20) as session:
        session.wait(lambda text: reading_mark(text) == reading_mark(saved), "saved reading position")
        require(session.query_count == 0, "Explicit cell size unexpectedly queried geometry")
        session.send(b"\x03")
        session.exit()
        session.save(evidence, "restored")
        checks += ["explicit cell override", "saved position restore", "Ctrl+C orderly close"]
    environment = os.environ.copy()
    for name in ("HOME", "XDG_STATE_HOME", "LOCALAPPDATA"):
        environment.pop(name, None)
    with PtyReader([exe, "--cell-size", "10x20", "--no-state", book], environment=environment) as session:
        session.wait(lambda text: "BEGIN READING TEXT" in text, "no-state without HOME")
        session.send(b"\x0f\x01" + ('"' + str(second) + '"').encode("utf-8") + b"\r")
        session.wait(lambda text: "SECOND BOOK BEGIN" in text, "quoted UTF-8 path Enter")
        session.send(b"\x11")
        session.exit()
        session.save(evidence, "path")
        checks += ["no-state without home", "UTF-8 quoted path Enter", "Ctrl+Q orderly close"]
    with PtyReader([exe, "--no-state", book], query_prefix=b"\x1bOQ") as session:
        session.wait(lambda text: "Commands / Tab focus" in text and "Open book" in text, "retained startup F2")
        session.send(b"\x03")
        session.exit()
        session.save(evidence, "retained")
        checks.append("retained preflight keyboard input")
    prefix = b"\x0f\x01" + str(second).encode("utf-8")
    split = prefix.index("д".encode("utf-8")) + 1
    with PtyReader([exe, "--no-state", book], native_suffix=prefix[:split],
                   query_prefix=prefix[split:] + b"\r") as session:
        session.wait(lambda text: "SECOND BOOK BEGIN" in text, "fragmented startup UTF-8 path")
        session.send(b"\x03")
        session.exit()
        session.save(evidence, "fragmented-utf8")
        checks.append("UTF-8 scalar joined across native preflight and graphics startup")
    lookalike = b"\x1b[200~\x1b[6;256;256t\x1b[201~\x1b[6;0;4t"
    with PtyReader([exe, "--no-state", book], query_prefix=lookalike) as session:
        session.wait(lambda text: "BEGIN READING TEXT" in text, "paste-aware geometry")
        session.settle()
        # Exact deterministic SIXEL placement/extent must match the initial 10x20
        # grid. A pasted 256x256 lookalike would change encoded image geometry.
        actual_raster = re.search(rb"\x1bP[0-9;]*q.*?\x1b\\", session.raw, re.DOTALL)
        require(actual_raster and actual_raster.group(0) == baseline_raster,
                "Pasted/invalid geometry lookalike replaced the true cell dimensions")
        session.send(b"\x03")
        session.exit()
        session.save(evidence, "lookalikes")
        checks.append("pasted and invalid geometry replies ignored")
    # Leave a paste open in native setup; forged geometry/capability reports in
    # the next graphics phase must remain paste bytes rather than probe evidence.
    forged = b"\x1b[6;256;256t\x1b[?62;4;6;22c\x1b[?80;2$y"
    with PtyReader([exe, "--no-state", book], native_suffix=b"\x1b[200~",
                   query_prefix=forged + b"\x1b[201~") as session:
        session.wait(lambda text: "BEGIN READING TEXT" in text, "native/graphics paste boundary")
        session.settle()
        actual_raster = re.search(rb"\x1bP[0-9;]*q.*?\x1b\\", session.raw, re.DOTALL)
        require(actual_raster and actual_raster.group(0) == baseline_raster,
                "Pasted replies crossed the native/graphics boundary and changed raster geometry")
        session.send(b"\x03")
        session.exit()
        session.save(evidence, "paste-boundary")
        checks.append("native/graphics handoff preserves bracketed-paste parser boundary")
    with PtyReader([exe, "--no-state", book], mode_replies=False) as session:
        session.exit(expected=4)
        require(b"Could not open the native Portals graphics terminal" in session.raw,
                "Missing native mode replies did not report the native setup failure")
        require(session.query_count == 0, "Graphics probe ran before native mode setup completed")
        require(session.screen.alt_enter == session.screen.alt_leave,
                "Missing native modes left the alternate screen active")
        session.save(evidence, "missing-modes")
        checks.append("missing native mode replies fail before graphics and restore terminal state")
    with PtyReader([exe, "--no-state", book], geometry=False) as session:
        session.exit(expected=4)
        require(b"SIXEL screen-origin support and graphics cell metrics" in session.raw,
                "Missing geometry did not report the graphics capability failure")
        require(session.screen.alt_enter and session.screen.alt_leave,
                "Graphics timeout did not restore the already-open native alternate screen")
        session.save(evidence, "timeout")
        checks.append("graphics timeout restores native modes and alternate screen")
    return {"passed": True, "checks": checks, "count": len(checks),
            "python": sys.version, "platform": sys.platform,
            "physical_rendering_verified": False, "host_capabilities": synthetic_graphics_profile()}


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", type=Path, default=Path("build/linux-debug/reader"), help="Reader executable")
    parser.add_argument("--evidence-dir", type=Path, required=True, help="New private directory for fixtures, VT and JSON")
    args = parser.parse_args()
    require(sys.platform.startswith("linux"), "This harness requires Linux PTYs")
    require(args.exe.is_file(), "Build Reader before running the smoke harness")
    evidence = args.evidence_dir.resolve()
    evidence.mkdir(parents=True, exist_ok=False)
    try:
        result = run(args.exe.resolve(), evidence)
    except Exception as error:
        (evidence / "result.json").write_text(json.dumps({"passed": False, "error": str(error)}, indent=2) + "\n")
        raise
    (evidence / "result.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
