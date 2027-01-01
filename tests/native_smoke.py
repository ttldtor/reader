# Copyright (c) 2026 ttldtor.
# SPDX-License-Identifier: BSL-1.0

"""Headless native Reader smoke: python tests/native_smoke.py --exe build/windows-debug/reader.exe.

Creates a hidden child attached to an owned Windows ConPTY, a private FB2 fixture,
state directory, raw VT captures and JSON/screenshots-as-text evidence. Never
opens a GUI or touches unrelated processes. Requires Windows 10 1809 or later.
SIXEL assertions inspect transport framing, not physical pixels. DA1/SIXEL and
DECRQM80 replies are explicit synthetic capabilities of this test host, not
evidence that an attached physical terminal has those capabilities. Older inbox
ConPTY versions filter SIXEL; use --conpty-dll with an existing modern runtime.
Exit codes:
0 passed/help, 1 assertion/native runtime failure, 2 invalid CLI arguments.
"""

from __future__ import annotations

import argparse
import base64
import codecs
import ctypes as c
from ctypes import wintypes as w
import json
import hashlib
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import threading
import time
import unicodedata
import zlib
import zipfile


class Coord(c.Structure):
    _fields_ = [("x", w.SHORT), ("y", w.SHORT)]


class StartupInfo(c.Structure):
    _fields_ = [("cb", w.DWORD), ("reserved", w.LPWSTR), ("desktop", w.LPWSTR),
                ("title", w.LPWSTR), ("x", w.DWORD), ("y", w.DWORD),
                ("xsize", w.DWORD), ("ysize", w.DWORD), ("xchars", w.DWORD),
                ("ychars", w.DWORD), ("fill", w.DWORD), ("flags", w.DWORD),
                ("show", w.WORD), ("reserved2size", w.WORD), ("reserved2", c.c_void_p),
                ("stdin", w.HANDLE), ("stdout", w.HANDLE), ("stderr", w.HANDLE)]


class StartupInfoEx(c.Structure):
    _fields_ = [("startup", StartupInfo), ("attributes", c.c_void_p)]


class ProcessInfo(c.Structure):
    _fields_ = [("process", w.HANDLE), ("thread", w.HANDLE),
                ("pid", w.DWORD), ("tid", w.DWORD)]


class JobAccounting(c.Structure):
    """JOBOBJECT_BASIC_ACCOUNTING_INFORMATION includes exited descendants."""
    _fields_ = [("times", c.c_int64 * 4), ("page_faults", w.DWORD), ("total", w.DWORD),
                ("active", w.DWORD), ("terminated", w.DWORD)]


class BasicJobLimits(c.Structure):
    _fields_ = [("process_time", c.c_int64), ("job_time", c.c_int64), ("flags", w.DWORD),
                ("minimum_ws", c.c_size_t), ("maximum_ws", c.c_size_t), ("active", w.DWORD),
                ("affinity", c.c_size_t), ("priority", w.DWORD), ("scheduling", w.DWORD)]


class JobLimits(c.Structure):
    _fields_ = [("basic", BasicJobLimits), ("io", c.c_uint64 * 6),
                ("process_memory", c.c_size_t), ("job_memory", c.c_size_t),
                ("peak_process", c.c_size_t), ("peak_job", c.c_size_t)]

def require(value, message):
    if not value:
        raise AssertionError(message)


def kernel_api(conpty_dll=None):
    api = c.WinDLL("kernel32", use_last_error=True)
    signatures = {
        "GetStdHandle": ([w.DWORD], w.HANDLE),
        "SetStdHandle": ([w.DWORD, w.HANDLE], w.BOOL),
        "CreateJobObjectW": ([c.c_void_p, w.LPCWSTR], w.HANDLE),
        "SetInformationJobObject": ([w.HANDLE, c.c_int, c.c_void_p, w.DWORD], w.BOOL),
        "GetProcessMitigationPolicy": ([w.HANDLE, c.c_int, c.c_void_p, c.c_size_t], w.BOOL),
        "QueryInformationJobObject": ([w.HANDLE, c.c_int, c.c_void_p, w.DWORD, c.POINTER(w.DWORD)], w.BOOL),
        "AssignProcessToJobObject": ([w.HANDLE, w.HANDLE], w.BOOL),
        "ResumeThread": ([w.HANDLE], w.DWORD),
        "CreatePipe": ([c.POINTER(w.HANDLE), c.POINTER(w.HANDLE), c.c_void_p, w.DWORD], w.BOOL),
        "CloseHandle": ([w.HANDLE], w.BOOL),
        "CreatePseudoConsole": ([Coord, w.HANDLE, w.HANDLE, w.DWORD, c.POINTER(w.HANDLE)], c.c_long),
        "ResizePseudoConsole": ([w.HANDLE, Coord], c.c_long),
        "ClosePseudoConsole": ([w.HANDLE], None),
        "InitializeProcThreadAttributeList": ([c.c_void_p, w.DWORD, w.DWORD, c.POINTER(c.c_size_t)], w.BOOL),
        "UpdateProcThreadAttribute": ([c.c_void_p, w.DWORD, c.c_size_t, c.c_void_p,
                                        c.c_size_t, c.c_void_p, c.c_void_p], w.BOOL),
        "DeleteProcThreadAttributeList": ([c.c_void_p], None),
        "CreateProcessW": ([w.LPCWSTR, w.LPWSTR, c.c_void_p, c.c_void_p, w.BOOL,
                            w.DWORD, c.c_void_p, w.LPCWSTR, c.POINTER(StartupInfoEx),
                            c.POINTER(ProcessInfo)], w.BOOL),
        "ReadFile": ([w.HANDLE, c.c_void_p, w.DWORD, c.POINTER(w.DWORD), c.c_void_p], w.BOOL),
        "WriteFile": ([w.HANDLE, c.c_void_p, w.DWORD, c.POINTER(w.DWORD), c.c_void_p], w.BOOL),
        "WaitForSingleObject": ([w.HANDLE, w.DWORD], w.DWORD),
        "GetExitCodeProcess": ([w.HANDLE, c.POINTER(w.DWORD)], w.BOOL),
        "TerminateProcess": ([w.HANDLE, w.UINT], w.BOOL),
        "GetCurrentThreadId": ([], w.DWORD),
        "OpenThread": ([w.DWORD, w.BOOL, w.DWORD], w.HANDLE),
        "CancelSynchronousIo": ([w.HANDLE], w.BOOL),
        "CancelIoEx": ([w.HANDLE, c.c_void_p], w.BOOL),
    }
    if conpty_dll:
        modern = c.WinDLL(str(conpty_dll), use_last_error=True)
        api._conpty_module = modern
        for short in ("CreatePseudoConsole", "ResizePseudoConsole", "ClosePseudoConsole"):
            setattr(api, short, getattr(modern, "Conpty" + short))
    for name, (args, result) in signatures.items():
        function = getattr(api, name)
        function.argtypes, function.restype = args, result
    return api


class Screen:
    """Small streaming VT observer for text/CUP/erase; never interprets SIXEL pixels."""

    def __init__(self, columns, rows):
        self.columns, self.rows = columns, rows
        self.grid = [[" "] * columns for _ in range(rows)]
        self.styles = [[(None, None)] * columns for _ in range(rows)]
        self.foreground = self.background = None
        self.x = self.y = 0
        self.state = "ground"
        self.sequence = ""
        self.dcs_count = 0
        self.can_count = 0
        self.alt_enter = self.alt_leave = False
        self.decoder = codecs.getincrementaldecoder("utf-8")("replace")

    def resize(self, columns, rows):
        self.columns, self.rows = columns, rows
        self.grid = [[" "] * columns for _ in range(rows)]
        self.styles = [[(None, None)] * columns for _ in range(rows)]
        self.x = self.y = 0

    def text(self):
        return "\n".join("".join(row).rstrip() for row in self.grid)

    def style_at(self, phrase):
        """Observe emitted RGB presentation at one uniquely visible text token."""
        matches = [(row, "".join(line).index(phrase)) for row, line in enumerate(self.grid)
                   if phrase in "".join(line)]
        require(len(matches) == 1, "Expected one visible style sample: " + phrase)
        row, column = matches[0]
        return self.styles[row][column]

    def csi(self, sequence):
        final, body = sequence[-1], sequence[:-1]
        private = body.startswith("?")
        body = body.lstrip("?>!")
        values = [int(value or "0") if value.isdigit() or not value else 0
                  for value in body.split(";")]
        value = values[0] if values else 0
        if final == "m":
            index = 0
            while index < len(values):
                item = values[index]
                if item == 0:
                    self.foreground = self.background = None
                elif item in (38, 48) and values[index + 1:index + 2] == [2] and index + 4 < len(values):
                    rgb = tuple(values[index + 2:index + 5])
                    if item == 38:
                        self.foreground = rgb
                    else:
                        self.background = rgb
                    index += 4
                elif item == 39:
                    self.foreground = None
                elif item == 49:
                    self.background = None
                index += 1
        elif final in "Hf":
            self.y = min(self.rows - 1, max(0, value - 1))
            self.x = min(self.columns - 1, max(0, (values[1] if len(values) > 1 else 1) - 1))
        elif final == "G":
            self.x = min(self.columns - 1, max(0, value - 1))
        elif final == "d":
            self.y = min(self.rows - 1, max(0, value - 1))
        elif final in "ABCD":
            amount = value or 1
            self.y = min(self.rows - 1, max(0, self.y + (amount if final == "B" else -amount if final == "A" else 0)))
            self.x = min(self.columns - 1, max(0, self.x + (amount if final == "C" else -amount if final == "D" else 0)))
        elif final == "J":
            if value in (2, 3):
                self.grid = [[" "] * self.columns for _ in range(self.rows)]
            elif value == 0:
                self.grid[self.y][self.x:] = [" "] * (self.columns - self.x)
                for row in range(self.y + 1, self.rows):
                    self.grid[row] = [" "] * self.columns
        elif final == "K":
            start, end = (0, self.columns) if value == 2 else (0, self.x + 1) if value == 1 else (self.x, self.columns)
            self.grid[self.y][start:end] = [" "] * (end - start)
        elif final == "X":
            end = min(self.columns, self.x + (value or 1))
            self.grid[self.y][self.x:end] = [" "] * (end - self.x)
        elif private and final in "hl" and 1049 in values:
            if final == "h":
                self.alt_enter = True
                self.grid = [[" "] * self.columns for _ in range(self.rows)]
            else:
                self.alt_leave = True

    def feed(self, data):
        for char in self.decoder.decode(data):
            if char in "\x18\x1a":
                self.can_count += 1
                self.state = "ground"
                continue
            if self.state == "ground":
                if char == "\x1b":
                    self.state = "escape"
                elif char == "\r":
                    self.x = 0
                elif char == "\n":
                    self.y = min(self.rows - 1, self.y + 1)
                elif char == "\b":
                    self.x = max(0, self.x - 1)
                elif char >= " " and char != "\x7f":
                    if unicodedata.combining(char):
                        continue
                    self.grid[self.y][self.x] = char
                    self.styles[self.y][self.x] = (self.foreground, self.background)
                    width = 2 if unicodedata.east_asian_width(char) in ("W", "F") else 1
                    # A wide glyph replaces both cells, including previous narrow text.
                    if width == 2 and self.x + 1 < self.columns:
                        self.grid[self.y][self.x + 1] = " "
                        self.styles[self.y][self.x + 1] = (self.foreground, self.background)
                    self.x = min(self.columns - 1, self.x + width)
            elif self.state == "escape":
                self.sequence = ""
                self.state = {"[": "csi", "P": "dcs", "]": "osc", "_": "osc", "^": "osc"}.get(char, "ground")
                if char == "P":
                    self.dcs_count += 1
            elif self.state == "csi":
                self.sequence += char
                if "@" <= char <= "~":
                    self.csi(self.sequence)
                    self.state = "ground"
                elif len(self.sequence) > 256:
                    self.state = "ground"
            elif self.state in ("dcs", "osc"):
                if char == "\x1b":
                    self.string_state = self.state
                    self.state = "string_escape"
                elif char == "\x07" and self.state == "osc":
                    self.state = "ground"
            elif self.state == "string_escape":
                self.state = "ground" if char == "\\" else self.string_state


class ConPty:
    """Owned transport with explicit synthetic SIXEL/DECSDM capability replies.

    query_reply separately opts into a synthetic CSI16t cell response. Capability
    emulation is required even with Reader's explicit --cell-size override.
    """
    SYNTHETIC_GRAPHICS = "DA1 ?62;4;6;22c + DECRQM80 reset (?80;2$y); no physical terminal qualification"
    MAX_CAPTURE = 64 * 1024 * 1024

    def __init__(self, command, columns=110, rows=34, conpty_dll=None, query_reply=False, default_colors=None):
        self.api = kernel_api(conpty_dll)
        self.handles = []
        self.console = w.HANDLE()
        self.process = ProcessInfo()
        self.raw = bytearray()
        self.screen = Screen(columns, rows)
        self.condition = threading.Condition()
        self.last_output = time.monotonic()
        self.reader_error = None
        self.reader = None
        self.input = self.output = None
        self.write_lock = threading.Lock()
        self.query_reply = query_reply
        self.query_count = 0
        self.default_colors = default_colors or {}
        self.color_queries = {10: 0, 11: 0}
        self.capability_queries = {"da1": 0, "decrqm80": 0}
        self.query_tail = bytearray()
        self.job = None
        self.closed = False
        self.forced = False
        try:
            self.job = self.api.CreateJobObjectW(None, None)
            require(self.job, "Create owned job failed")
            limits = JobLimits()
            limits.basic.flags = 0x2000
            require(self.api.SetInformationJobObject(self.job, 9, c.byref(limits), c.sizeof(limits)),
                    "Set owned job cleanup failed")
            input_read, self.input = self.pipe()
            self.output, output_write = self.pipe()
            result = self.api.CreatePseudoConsole(Coord(columns, rows), input_read, output_write, 0, c.byref(self.console))
            require(result == 0, f"CreatePseudoConsole HRESULT {result:#x}")

            size = c.c_size_t()
            self.api.InitializeProcThreadAttributeList(None, 1, 0, c.byref(size))
            attributes = c.create_string_buffer(size.value)
            require(self.api.InitializeProcThreadAttributeList(attributes, 1, 0, c.byref(size)), "Initialize attributes failed")
            try:
                require(self.api.UpdateProcThreadAttribute(attributes, 0, 0x20016, self.console,
                                                           c.sizeof(w.HANDLE), None, None), "Set ConPTY attribute failed")
                startup = StartupInfoEx()
                startup.startup.cb = c.sizeof(startup)
                startup.startup.flags = 1
                startup.startup.show = 0
                startup.attributes = c.cast(attributes, c.c_void_p)
                line = c.create_unicode_buffer(subprocess.list2cmdline([str(part) for part in command]))
                # ConPTY supplies the child's standard console handles. Prevent
                # this harness's redirected stdout/stderr from overriding them.
                ids = [w.DWORD(value & 0xffffffff) for value in (-10, -11, -12)]
                original = [self.api.GetStdHandle(value) for value in ids]
                try:
                    for value in ids:
                        require(self.api.SetStdHandle(value, None), "Clear harness standard handle failed")
                    require(self.api.CreateProcessW(None, line, None, None, False, 0x80000 | 0x4,
                                                     None, None, c.byref(startup), c.byref(self.process)),
                            f"CreateProcessW failed: {c.get_last_error()}")
                    self.handles.append(w.HANDLE(self.process.thread))
                    require(self.api.AssignProcessToJobObject(self.job, self.process.process),
                            f"Assign owned child job failed: {c.get_last_error()}")
                    require(self.api.ResumeThread(self.process.thread) != 0xffffffff, "Resume owned child failed")
                finally:
                    for value, handle in zip(ids, original):
                        self.api.SetStdHandle(value, handle)
            finally:
                self.api.DeleteProcThreadAttributeList(attributes)
            self.close_handle(input_read)
            self.close_handle(output_write)
            self.close_handle(self.process.thread)
            self.reader = threading.Thread(target=self.read_output, name="reader-smoke-output", daemon=True)
            self.reader.start()
        except BaseException:
            self.close()
            raise

    def pipe(self):
        read, write = w.HANDLE(), w.HANDLE()
        require(self.api.CreatePipe(c.byref(read), c.byref(write), None, 65536), "CreatePipe failed")
        self.handles.extend([read, write])
        return read, write

    def close_handle(self, handle):
        if handle:
            self.api.CloseHandle(handle)
            value = handle.value if hasattr(handle, "value") else handle
            self.handles = [item for item in self.handles if item.value != value]

    def read_output(self):
        buffer = c.create_string_buffer(65536)
        try:
            while True:
                count = w.DWORD()
                success = self.api.ReadFile(self.output, buffer, len(buffer), c.byref(count), None)
                if not success or not count.value:
                    break
                data = buffer.raw[:count.value]
                self.query_tail.extend(data)
                consumed = 0
                for query in re.finditer(rb"\x1b\[(?:16t|c|\?80\$p)|\x1b\](?:10|11);\?(?:\x07|\x1b\\)", self.query_tail):
                    consumed = query.end()
                    if query.group(0).startswith(b"\x1b]"):
                        selector = int(query.group(0)[2:4])
                        self.color_queries[selector] += 1
                        if selector in self.default_colors:
                            self.send(self.default_colors[selector])
                    elif query.group(0) == b"\x1b[c":
                        self.capability_queries["da1"] += 1
                        self.send(b"\x1b[?62;4;6;22c")
                    elif query.group(0) == b"\x1b[?80$p":
                        self.capability_queries["decrqm80"] += 1
                        self.send(b"\x1b[?80;2$y")
                    elif self.query_reply:
                        self.query_count += 1
                        self.send(b"\x1b[6;20;10t")
                # Consume complete queries once, retaining only enough suffix for
                # a query split across arbitrary output reads or native reopen.
                self.query_tail[:] = self.query_tail[consumed:][-32:]
                with self.condition:
                    if len(self.raw) + len(data) > self.MAX_CAPTURE:
                        raise AssertionError("ConPTY capture exceeded 64 MiB")
                    self.raw.extend(data)
                    self.screen.feed(data)
                    self.last_output = time.monotonic()
                    self.condition.notify_all()
        except BaseException as error:
            with self.condition:
                self.reader_error = repr(error)
                self.condition.notify_all()

    def alive(self):
        return bool(self.process.process) and self.api.WaitForSingleObject(self.process.process, 0) == 258

    def text(self):
        with self.condition:
            return self.screen.text()

    def wait(self, predicate, description, timeout=8):
        deadline = time.monotonic() + timeout
        with self.condition:
            while time.monotonic() < deadline:
                require(not self.reader_error, f"Output reader failed: {self.reader_error}")
                if predicate(self.screen.text()):
                    return self.screen.text()
                if not self.alive():
                    raise AssertionError(f"Reader exited while waiting for {description}; output: {self.raw[-1000:]!r}")
                self.condition.wait(min(0.05, deadline - time.monotonic()))
        raise AssertionError(f"Timed out waiting for {description}; screen:\n{self.text()}")

    def settle(self, timeout=3):
        deadline = time.monotonic() + timeout
        with self.condition:
            while time.monotonic() < deadline:
                if time.monotonic() - self.last_output >= 0.2:
                    return self.screen.text()
                self.condition.wait(0.03)
        raise AssertionError("Reader output did not settle")

    def send(self, data):
        require(self.alive(), "Reader exited before input")
        with self.write_lock:
            owner = self.api.OpenThread(1, False, self.api.GetCurrentThreadId())
            require(owner, "Open owned input writer thread failed")
            finished = threading.Event()
            def watchdog():
                if not finished.wait(2):
                    while not finished.is_set():
                        self.api.CancelSynchronousIo(owner)
                        finished.wait(0.01)
            monitor = threading.Thread(target=watchdog, name="reader-smoke-input-watchdog", daemon=True)
            monitor.start()
            try:
                count = w.DWORD()
                require(self.api.WriteFile(self.input, data, len(data), c.byref(count), None) and count.value == len(data),
                        "Writing owned ConPTY input failed or timed out")
            finally:
                finished.set()
                monitor.join(3)
                require(not monitor.is_alive(), "Owned input watchdog did not stop")
                self.api.CloseHandle(owner)
    def resize(self, columns, rows):
        with self.condition:
            self.screen.resize(columns, rows)
            require(self.api.ResizePseudoConsole(self.console, Coord(columns, rows)) == 0, "ResizePseudoConsole failed")

    def dynamic_code_policy(self):
        """Read the child's effective Windows dynamic code policy while the document is visible."""
        process_dynamic_code_policy = 2
        flags = w.DWORD()
        require(self.api.GetProcessMitigationPolicy(self.process.process, process_dynamic_code_policy,
                                                    c.byref(flags), c.sizeof(flags)),
                f"GetProcessMitigationPolicy failed: {c.get_last_error()}")
        return flags.value

    def total_job_processes(self):
        """Count processes since assignment before ResumeThread, including short-lived children."""
        accounting = JobAccounting()
        basic_accounting_information = 1
        require(self.api.QueryInformationJobObject(self.job, basic_accounting_information,
                                                    c.byref(accounting), c.sizeof(accounting), None),
                f"QueryInformationJobObject failed: {c.get_last_error()}")
        return accounting.total

    def exit(self, timeout=8):
        require(self.api.WaitForSingleObject(self.process.process, int(timeout * 1000)) == 0, "Reader exit timed out")
        code = w.DWORD()
        require(self.api.GetExitCodeProcess(self.process.process, c.byref(code)), "GetExitCodeProcess failed")
        self.settle()
        return code.value

    def close(self):
        if self.closed:
            return
        self.closed = True
        if self.alive():
            self.forced = True
            self.api.TerminateProcess(self.process.process, 97)
            self.api.WaitForSingleObject(self.process.process, 3000)
        if self.job:
            self.api.CloseHandle(self.job)
            self.job = None
        if self.console:
            # Keep draining output while ConPTY closes. Closing it on the same
            # thread as a stalled output reader can otherwise deadlock cleanup.
            console = self.console
            closer = threading.Thread(target=lambda: self.api.ClosePseudoConsole(console),
                                      name="reader-smoke-conpty-close", daemon=True)
            closer.start()
            closer.join(3)
            if closer.is_alive() and self.output:
                self.close_handle(self.output)
                self.output = None
                closer.join(1)
            require(not closer.is_alive(), "Owned ConPTY close exceeded cleanup bound")
            self.console = w.HANDLE()
        if self.input:
            self.close_handle(self.input)
            self.input = None
        if self.reader:
            self.reader.join(3)
        if self.output:
            self.api.CancelIoEx(self.output, None)
        for handle in self.handles[:]:
            self.close_handle(handle)
        if self.process.process:
            self.api.CloseHandle(self.process.process)
            self.process.process = None
        if self.reader:
            self.reader.join(1)
            require(not self.reader.is_alive(), "Owned output reader did not terminate")


def fixture(path, tall=False):
    width, height = 120, (1200 if tall else 100)
    pixels = b"".join(b"\0" + bytes([40, 120 + y % 80, 190]) * width for y in range(height))
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))
    png = b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(pixels)) + chunk(b"IEND", b"")
    paragraphs = "".join(f"<p>SCROLL LINE {i:03d} Original private smoke text wraps across the reading viewport to verify reflow and exact navigation.</p>" for i in range(1, 61))
    tail = "".join(f"<p>CHAPTER TWO LINE {i:03d} Reading continues after the contents jump.</p>" for i in range(1, 26))
    data = f'''<?xml version="1.0" encoding="UTF-8"?>
<FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0" xmlns:l="http://www.w3.org/1999/xlink">
<description><title-info><book-title>Headless smoke book</book-title></title-info></description>
<body><section id="first"><title><p>SMOKE CHAPTER ONE</p></title><p>BEGIN READING TEXT</p><p>CJK WIDTH 中文測試漢字。</p>
<p>Follow <a l:href="#note" type="note">NOTE-LINK</a> for the original footnote.</p><image l:href="#picture"/>{paragraphs}</section>
<section id="second"><title><p>SMOKE CHAPTER TWO</p></title><p>SECOND CHAPTER TARGET</p>{tail}</section></body>
<body name="notes"><section id="note"><p>FOOTNOTE TARGET ORIGINAL TEXT.</p></section></body>
<binary id="picture" content-type="image/png">{base64.b64encode(png).decode()}</binary></FictionBook>'''
    if tall:
        data = data.replace('<a l:href="#note" type="note">NOTE-LINK</a>', "plain text without a link")
    path.write_text(data, encoding="utf-8")


def synthetic_graphics_profile():
    """Evidence label for emulated reports, independent of physical terminal pixels."""
    return {"da1": "CSI ?62;4;6;22c (synthetic SIXEL)",
            "decrqm80": "CSI ?80;2$y (synthetic reset DECSDM)",
            "physical_terminal_qualified": False}


def contents_visible(text):
    """Observe the native contents frame and its own selection footer."""
    return "Contents" in text and bool(re.search(r"\b\d+/\d+ \| [^|\n]* read \| [^|\n]* menu", text))


def reading_mark(text):
    """Observe logical (one-based block, byte/fraction) metadata, never a global visual row."""
    match = re.search(r"\bblock\s+(\d+)/\d+\s*\|\s*(?:byte\s+(\d+)|image\s+([0-9.]+)%)", text)
    if not match:
        return None
    offset = int(match[2]) if match[2] is not None else float(match[3])
    return int(match[1]), offset


def rasters(session):
    return re.findall(rb"\x1bP[0-9;]*q.*?\x1b\\", bytes(session.raw), re.DOTALL)


MODE_WRAPPER = r"""
import ctypes as c
from ctypes import wintypes as w
import json
import os
from pathlib import Path
import subprocess
import sys
k = c.WinDLL('kernel32', use_last_error=True)
k.GetStdHandle.argtypes, k.GetStdHandle.restype = [w.DWORD], w.HANDLE
k.GetConsoleMode.argtypes = [w.HANDLE, c.POINTER(w.DWORD)]
def snapshot():
    modes = []
    for stream in (-10, -11):
        mode = w.DWORD()
        if not k.GetConsoleMode(k.GetStdHandle(stream & 0xffffffff), c.byref(mode)):
            raise OSError(c.get_last_error(), 'GetConsoleMode in owned child wrapper')
        modes.append(mode.value)
    return {'modes': modes, 'input_cp': k.GetConsoleCP(), 'output_cp': k.GetConsoleOutputCP()}
before = snapshot()
os.environ.pop("LOCALAPPDATA", None)
result = subprocess.run(sys.argv[2:])
after = snapshot()
Path(sys.argv[1]).write_text(json.dumps({'before': before, 'after': after, 'reader_exit': result.returncode, 'localappdata_present': 'LOCALAPPDATA' in os.environ}), encoding='utf-8')
raise SystemExit(result.returncode if before == after else 96)
"""
class ResizeDuringProbe(ConPty):
    """Hold one cell reply so the owner can resize during raster negotiation."""

    def __init__(self, *args, **kwargs):
        self.probe_held = threading.Event()
        self.probe_release = threading.Event()
        self.probe_delayed = False
        super().__init__(*args, **kwargs)

    def send(self, data):
        if data == b"\x1b[6;20;10t" and self.query_count == 2 and not self.probe_delayed:
            self.probe_delayed = True
            self.probe_held.set()
            require(self.probe_release.wait(1), "Resize owner did not release the cell reply")
        return super().send(data)


def plain_text_resize(exe, evidence, conpty_dll=None):
    """Check preserved TXT wrap/scroll and a restored startup geometry race.

    Uses only original fixtures and owned hidden sessions. Synthetic graphics
    reports do not qualify physical Windows Terminal pixels or timing.
    """
    source = evidence / "preserved-resize.txt"
    line = "WIDTH_BEGIN " + "0123456789" * 7 + " WIDTH_END"
    source.write_text(line + "\nAFTER_RESIZE_LINE\n" +
                      "".join(f"RESIZE_ROW_{row:03d}\n" for row in range(120)), encoding="utf-8")
    command = [exe, "--no-state", "--columns", "110", source]
    results = []
    for initial in (140, 50):
        session = None
        try:
            session = ConPty(command, initial, 32, conpty_dll=conpty_dll, query_reply=True)
            session.wait(lambda text: "AFTER_RESIZE_LINE" in text, "preserved TXT initial frame")
            for index, width in enumerate((50 if initial == 140 else 140, 40, 120, 50, 140)):
                queries = session.query_count
                session.resize(width, 32)
                frame = session.wait(lambda text: session.query_count > queries and
                                     "WIDTH_END" in text and "AFTER_RESIZE_LINE" in text,
                                     "preserved TXT resize without keyboard input")
                require((line in frame) == (width >= 120), "Preserved TXT did not wrap to the new width")
                (evidence / f"txt-resize-{initial}-{index}-{width}.txt").write_text(frame, encoding="utf-8")
            session.resize(50, 32)
            session.wait(lambda text: "AFTER_RESIZE_LINE" in text, "narrow TXT before navigation")
            origin = reading_mark(session.text())
            session.send(b"\x1b[6~")
            session.wait(lambda text: reading_mark(text) is not None and reading_mark(text) > origin and
                         "AFTER_RESIZE_LINE" not in text, "preserved TXT PageDown after resize")
            session.send(b"\x1b[21~")
            require(session.exit() == 0, "Preserved TXT resize exit was nonzero")
            require(not session.forced, "Preserved TXT resize required forced cleanup")
            results.append({"initial_columns": initial, "resize_count": 6, "navigation": "PageDown", "exit": 0})
        finally:
            if session:
                (evidence / f"txt-resize-{initial}.vt").write_bytes(session.raw)
                session.close()
    session = None
    try:
        session = ResizeDuringProbe(command, 140, 32, conpty_dll=conpty_dll, query_reply=True)
        session.wait(lambda text: "AFTER_RESIZE_LINE" in text, "TXT before negotiation race")
        session.resize(70, 32)
        require(session.probe_held.wait(5), "Reader did not renegotiate cell metrics after resize")
        session.resize(50, 32)
        session.probe_release.set()
        frame = session.wait(lambda text: session.query_count >= 3 and "WIDTH_END" in text and
                             "AFTER_RESIZE_LINE" in text, "TXT after geometry change during native open")
        require(line not in frame, "Recovered TXT retained the wide layout")
        (evidence / "txt-resize-during-open.txt").write_text(frame, encoding="utf-8")
        session.send(b"\x1b[21~")
        require(session.exit() == 0, "Geometry change during native open exited nonzero")
        require(not session.forced, "Geometry change during native open required forced cleanup")
        results.append({"case": "resize-during-open", "cell_queries": session.query_count, "exit": 0})
    finally:
        if session:
            session.probe_release.set()
            (evidence / "txt-resize-during-open.vt").write_bytes(session.raw)
            session.close()
    return results


def run_smoke(exe, evidence, conpty_dll=None):
    book = evidence / "smoke-book.fb2"
    fixture(book)
    state = evidence / "state"
    command = [exe, "--cell-size", "10x20", "--state-dir", state, book]
    results = {"exe": str(exe), "exe_sha256": hashlib.sha256(exe.read_bytes()).hexdigest(),
               "conpty_sha256": hashlib.sha256(conpty_dll.read_bytes()).hexdigest() if conpty_dll else None, "started_utc": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
               "checks": [], "host_capabilities": synthetic_graphics_profile(), "limitations": ["Transport/text observation only; no pixel rendering verdict.", ConPty.SYNTHETIC_GRAPHICS,
                "Main book uses explicit cell metrics; preserved TXT resize additionally negotiates synthetic CSI16t metrics."]}
    session = None

    def record(name, text):
        (evidence / f"{len(results['checks']):02d}-{name}.txt").write_text(text, encoding="utf-8")
        results["checks"].append({"name": name, "source_mark": reading_mark(text)})

    try:
        results["preserved_txt_resize"] = plain_text_resize(exe, evidence, conpty_dll)
        session = ConPty(command, conpty_dll=conpty_dll)
        initial = session.wait(lambda text: "BEGIN READING TEXT" in text and reading_mark(text) == (1, 0),
                               "initial Reader frame")
        session.settle()
        require("Commands" in initial and "Reading" not in initial.splitlines()[1] and "Contents" in initial,
                "Initial Reader menu/frame missing")
        record("initial", initial)
        require(len(rasters(session)) > 0, "Initial image did not emit a complete SIXEL DCS through ConPTY")
        session.send(b"\x1b[6~")
        down = session.wait(lambda text: reading_mark(text) is not None and reading_mark(text) > (1, 0), "PageDown")
        require("SCROLL LINE" in down and "BEGIN READING TEXT" not in down, "PageDown did not expose later text")
        record("page-down", down)
        session.send(b"\x1b[5~")
        up = session.wait(lambda text: reading_mark(text) == (1, 0) and "BEGIN READING TEXT" in text, "PageUp")
        record("page-up", up)
        session.send(b"\x1bOS")
        contents = session.wait(lambda text: contents_visible(text) and "SMOKE CHAPTER TWO" in text, "F4 contents")
        record("contents", contents)
        session.send(b"\x1b[B\r")
        jump = session.wait(lambda text: "SECOND CHAPTER TARGET" in text and "| reading" in text, "contents Enter jump")
        record("contents-jump", jump)
        session.send(b"\x1b[H")
        session.wait(lambda text: reading_mark(text) == (1, 0) and "NOTE-LINK" in text, "Home before link")
        session.send(b"\x1b[17~\r")
        note = session.wait(lambda text: "FOOTNOTE TARGET ORIGINAL TEXT" in text and reading_mark(text) > (1, 0),
                            "F6 Enter footnote")
        record("footnote", note)
        session.send(b"\x1b[1;3D")
        back = session.wait(lambda text: reading_mark(text) == (1, 0) and "BEGIN READING TEXT" in text, "Alt+Left back")
        record("back", back)
        session.send(b"\t")
        session.settle()
        require(session.alive(), "Tab quit Reader")
        session.send(b"\x1b[Z")
        session.settle()
        require(session.alive(), "Shift+Tab quit Reader")
        record("tab-roundtrip", session.text())
        # Tiny sizes exercise hidden panes and the two/three-column text layout
        # boundary. Text observations at these widths are diagnostic only.
        require("CJK WIDTH" in session.text(), "CJK fixture paragraph was not initially visible")
        for columns in (26, 28, 30, 31, 33):
            before = len(session.raw)
            session.resize(columns, 12)
            session.wait(lambda text: len(session.raw) > before,
                         f"tiny {columns}x12 resize output")
            tiny = session.settle()
            require(session.alive(), f"Reader exited at tiny {columns}x12 viewport")
            record(f"tiny-{columns}x12", tiny)
        session.resize(110, 34)
        recovered = session.wait(lambda text: "BEGIN READING TEXT" in text and
                                  "CJK WIDTH" in text and reading_mark(text) == (1, 0),
                                  "readable frame after tiny CJK viewport")
        require(session.alive(), "Reader did not survive restoring a readable viewport")
        record("tiny-restored", recovered)
        session.send(b"\x1b[6~")
        navigated = session.wait(lambda text: reading_mark(text) is not None and reading_mark(text) > (1, 0),
                                 "navigation after tiny CJK viewport")
        record("tiny-restored-navigation", navigated)
        session.send(b"\x1b[H")
        session.wait(lambda text: reading_mark(text) == (1, 0) and "CJK WIDTH" in text,
                     "Home after tiny CJK viewport")
        session.resize(82, 27)
        resized = session.wait(lambda text: reading_mark(text) is not None and "SCROLL LINE" in text,
                               "resize repaint/reflow")
        record("resize", resized)
        session.send(b"\x1b[6~")
        saved = session.wait(lambda text: reading_mark(text) is not None and reading_mark(text) > (1, 0), "scroll before save")
        saved_row = reading_mark(saved)
        record("save-position", saved)
        session.send(b"\x1b[21~")
        require(session.exit() == 0, "F10 Reader exit was nonzero")
        require(session.screen.alt_enter and session.screen.alt_leave, "Alternate screen enter/restore not observed")
        require(session.screen.can_count > 0, "No CAN parser boundaries were observed")
        require(session.screen.state not in ("dcs", "string_escape"), "Reader exited inside an incomplete graphics string")
        results["transport"] = {"dcs": session.screen.dcs_count, "can": session.screen.can_count,
                                "alternate_enter": session.screen.alt_enter, "alternate_leave": session.screen.alt_leave}
        session.close()
        (evidence / "first.vt").write_bytes(session.raw)
        require(not session.forced, "Normal exit needed forced cleanup")
        require(state.exists() and list(state.glob("*.xml")), "Position state file was not created")
        session = ConPty(command, 82, 27, conpty_dll=conpty_dll)
        restored = session.wait(lambda text: reading_mark(text) == saved_row,
                                "saved position on restart")
        record("restart-position", restored)
        session.send(b"\x1b[21~")
        require(session.exit() == 0, "Restart exit was nonzero")
        session.close()
        (evidence / "restart.vt").write_bytes(session.raw)
        require(not session.forced, "Restart needed forced cleanup")
        tall_book = evidence / "tall-image.fb2"
        fixture(tall_book, tall=True)
        session = ConPty([exe, "--cell-size", "10x20", "--no-state", tall_book],
                         conpty_dll=conpty_dll)
        session.wait(lambda text: "BEGIN READING TEXT" in text and len(rasters(session)) > 0,
                     "tall image initial frame")
        session.settle()
        origin = reading_mark(session.text())
        session.send(b"\x1b[17~")
        time.sleep(0.3)
        session.settle()
        require(reading_mark(session.text()) == origin and "No internal links" not in session.text(),
                "Inapplicable F6 changed the tall-image position or left a warning")
        record("tall-image-noop-link", session.text())
        before = rasters(session)
        session.send(b"\x1b[6~")
        scrolled = session.wait(lambda text: reading_mark(text) is not None and reading_mark(text) > origin and
                                 len(rasters(session)) > len(before), "image-only scroll")
        require(rasters(session)[-1] != before[-1], "Scrolled tall image reused previous raster payload")
        record("tall-image-scroll", scrolled)
        count = len(rasters(session))
        session.resize(60, 24)
        narrow = session.wait(lambda text: reading_mark(text) is not None and
                               len(rasters(session)) > count, "narrow tall-image reflow")
        record("tall-image-narrow", narrow)
        session.send(b"\x1b[21~")
        require(session.exit() == 0, "Tall-image exit was nonzero")
        session.close()
        (evidence / "tall-image.vt").write_bytes(session.raw)
        mode_path = evidence / "native-modes.json"
        query_command = [sys.executable, "-B", "-c", MODE_WRAPPER, mode_path,
                         exe, "--no-state", book]
        session = ConPty(query_command, conpty_dll=conpty_dll, query_reply=True)
        queried = session.wait(lambda text: "BEGIN READING TEXT" in text and len(rasters(session)) > 0,
                               "native CSI16t query startup")
        require(session.query_count > 0, "No CSI16t query was observed/replied to")
        record("geometry-query", queried)
        session.send(b"\x1b[21~")
        require(session.exit() == 0, "Geometry-query session or mode restoration failed")
        session.close()
        (evidence / "geometry-query.vt").write_bytes(session.raw)
        modes = json.loads(mode_path.read_text(encoding="utf-8"))
        require(modes["before"] == modes["after"] and modes["reader_exit"] == 0 and
                not modes["localappdata_present"],
                "Native console modes/code pages were not restored")
        results["native_query"] = {"queries_replied": session.query_count, "modes": modes,
                                   "cell_response": "CSI 6;20;10t (synthetic graphic units)",
                                   "capability_queries": session.capability_queries, "capabilities": ConPty.SYNTHETIC_GRAPHICS}
        # A second private book proves Enter opens the new path rather than
        # merely committing the editor draft or reloading the current document.
        second = evidence / "Вторая книга with spaces.fb2"
        second.write_text('<?xml version="1.0" encoding="UTF-8"?><FictionBook xmlns="http://www.gribuser.ru/xml/fictionbook/2.0"><body><section><p>OPEN BY ENTER TARGET</p></section></body></FictionBook>', encoding="utf-8")
        session = ConPty([exe, "--cell-size", "10x20", "--no-state", book], 80, 24, conpty_dll=conpty_dll)
        session.wait(lambda text: "BEGIN READING TEXT" in text, "path Enter initial document")
        session.send(b"\x0f\x01" + ('"' + str(second) + '"').encode("utf-8") + b"\r")
        entered = session.wait(lambda text: "OPEN BY ENTER TARGET" in text and
                                "BEGIN READING TEXT" not in text, "quoted Unicode path opened by Enter")
        record("path-enter", entered)
        session.send(b"\x0f\x01" + str(book).encode("utf-8") + b"\t")
        # Commands is a rendered input barrier: blur must finish before the
        # preserved document is asserted, rather than reading an old idle screen.
        session.send(b"\x1bOQ")
        session.wait(lambda text: "Menu / Tab focus" in text and "Read book" in text and "OPEN BY ENTER TARGET" not in text, "command barrier after path blur")
        session.send(b"\x1b[H\r")
        blurred = session.wait(lambda text: "OPEN BY ENTER TARGET" in text and reading_mark(text) is not None,
                                "same document after blur and command barrier")
        require("BEGIN READING TEXT" not in blurred, "Leaving the path editor opened a book without Enter")
        record("path-blur-keeps-book", blurred)
        missing = evidence / "missing-book.fb2"
        session.send(b"\x0f\x01" + str(missing).encode("utf-8") + b"\r")
        failed_open = session.wait(lambda text: any(message in text for message in
                                      ("Cannot open the local book", "Cannot inspect book source size")),
                                   "invalid Enter path diagnostic")
        require(session.alive() and "OPEN BY ENTER TARGET" in failed_open,
                "Invalid Enter path replaced the current readable document")
        record("invalid-path-keeps-book", failed_open)
        # Deliberately put Enter and F2 into the same input batch. A deferred
        # open must not steal focus back after the later Commands intent.
        session.send(b"\x0f\x01" + str(second).encode("utf-8") + b"\r\x1bOQ")
        rapid = session.wait(lambda text: "Menu / Tab focus" in text and "Read book" in text and "OPEN BY ENTER TARGET" not in text,
                             "rapid Enter followed by F2")
        record("rapid-enter-commands", rapid)
        session.send(b"\x1b[H\r")
        portrait = session.wait(lambda text: "OPEN BY ENTER TARGET" in text and reading_mark(text) is not None and
                                 "Cannot open" not in text, "valid Enter document after rapid commands")
        reading_border = portrait.splitlines()[1]
        require(reading_border.startswith("╭") and reading_border.rstrip().endswith("╮"),
                "Portrait reading retained a fixed command sidebar")
        record("portrait-reading-width", portrait)
        session.send(b"\x1bOQ")
        compact = session.wait(lambda text: "Menu / Tab focus" in text and "Read book" in text and "OPEN BY ENTER TARGET" not in text,
                               "F2 compact command view")
        record("compact-commands", compact)
        session.resize(40, 10)
        session.settle()
        session.send(b"\x1b[F")
        menu_end = session.wait(lambda text: "Quit" in text and "F10" in text, "last command revealed in a short viewport")
        record("commands-scroll-end", menu_end)
        session.send(b"\x1b[H")
        menu_home = session.wait(lambda text: "Read book" in text, "first command revealed")
        record("commands-scroll-home", menu_home)
        session.send(b"\r")
        returned = session.wait(lambda text: reading_mark(text) is not None and "OPEN BY ENTER TARGET" in text,
                                "command activation returns to reading")
        record("commands-read", returned)
        session.resize(110, 34)
        session.wait(lambda text: "Menu / Tab focus" not in text and "OPEN BY ENTER TARGET" in text,
                     "wide clean reading after resize")
        session.send(b"\x1bOQ")
        wide = session.wait(lambda text: "Menu / Tab focus" in text and "Find text" in text and
                             "OPEN BY ENTER TARGET" in text, "explicit wide sidebar commands")
        require(wide.count("Ctrl+F") == 1 and wide.count("F10") == 1, "Shortcuts duplicated across Reader panels")
        require("Contents" not in wide and "Previous link" not in wide,
                "Inapplicable commands leaked into the second book's catalog")
        record("commands-single-catalog", wide)
        session.send(b"\x1bOQ")
        hidden = session.wait(lambda text: "Menu / Tab focus" not in text and "OPEN BY ENTER TARGET" in text,
                               "desktop sidebar hidden")
        record("desktop-hide-commands", hidden)
        session.send(b"\x1b[21~")
        require(session.exit() == 0, "Reading-polish session exit failed")
        session.close()
        (evidence / "reading-polish.vt").write_bytes(session.raw)
        require(not session.forced, "Reading-polish session needed forced cleanup")
        code_book = evidence / "code.epub"
        with zipfile.ZipFile(code_book, "w") as archive:
            archive.writestr("mimetype", "application/epub+zip")
            archive.writestr("META-INF/container.xml", '<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container"><rootfiles><rootfile full-path="book.opf"/></rootfiles></container>')
            archive.writestr("book.opf", '<package xmlns="http://www.idpf.org/2007/opf" version="3.0"><manifest><item id="c" href="code.xhtml" media-type="application/xhtml+xml"/></manifest><spine><itemref idref="c"/></spine></package>')
            archive.writestr("code.xhtml", '<html xmlns="http://www.w3.org/1999/xhtml"><body><p>PROSE BEFORE</p><pre><code>int main() {\n    return 42;\n}\n\n// CODE END</code></pre><p>PROSE AFTER</p></body></html>')
        session = ConPty([exe, "--cell-size", "10x20", "--no-state", code_book], 100, 26, conpty_dll=conpty_dll)
        code_screen = session.wait(lambda text: "PROSE AFTER" in text and "// CODE END" in text, "preformatted EPUB rendering")
        lines = code_screen.splitlines()
        begin = next(i for i, line in enumerate(lines) if "int main()" in line)
        returned = next(i for i, line in enumerate(lines) if "return 42;" in line)
        end = next(i for i, line in enumerate(lines) if "// CODE END" in line)
        require(returned == begin + 1 and end == begin + 4, "Code newlines or blank lines collapsed in the Reader view")
        require(lines[returned].index("return 42;") - lines[begin].index("int main()") == 4,
                "Code indentation was lost in the Reader view")
        record("code-indentation-and-blank-line", code_screen)
        session.settle()
        prose_before = session.screen.style_at("PROSE BEFORE")
        prose_after = session.screen.style_at("PROSE AFTER")
        keyword = session.screen.style_at("return 42;")
        number = session.screen.style_at("42;")
        comment = session.screen.style_at("// CODE END")
        require(prose_before == prose_after, "Code presentation leaked into following prose")
        require(keyword[1] == number[1] == comment[1] and keyword[1] != prose_before[1],
                "Code background was not emitted consistently or leaked into prose")
        require(len({keyword[0], number[0], comment[0]}) == 3 and keyword[0] != prose_before[0],
                "Code keyword, number and comment token colors were not distinguishable")
        (evidence / "code-styles.json").write_text(json.dumps({
            "prose_before": prose_before, "prose_after": prose_after,
            "keyword": keyword, "number": number, "comment": comment,
        }, indent=2) + "\n", encoding="utf-8")
        record("code-presentation", session.text())
        session.send(b"\x1b[21~")
        require(session.exit() == 0, "Code EPUB session exit failed")
        session.close()
        (evidence / "code.vt").write_bytes(session.raw)
        results["limitations"] = ["Transport/text observation only; no physical pixel rendering verdict.",
                                  ConPty.SYNTHETIC_GRAPHICS,
                                  "Synthetic CSI16t reply verifies query handling, not physical WT dimensions."]
        results["conpty_dll"] = str(conpty_dll) if conpty_dll else "inbox Windows ConPTY"
        results["status"] = "passed"
    except BaseException as error:
        results["status"] = "failed"
        results["error"] = repr(error)
        if session:
            (evidence / "failure-screen.txt").write_text(session.text(), encoding="utf-8")
            (evidence / "failure.vt").write_bytes(session.raw)
        raise
    finally:
        if session:
            session.close()
        results["finished_utc"] = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
        (evidence / "result.json").write_text(json.dumps(results, indent=2), encoding="utf-8")
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", type=Path, default=Path("build/windows-debug/reader.exe"),
                        help="Reader executable (default: build/windows-debug/reader.exe)")
    parser.add_argument("--evidence-dir", type=Path,
                        help="New or empty evidence directory; default: unique .work/native-smoke timestamp directory")
    parser.add_argument("--conpty-dll", type=Path, help="Optional existing modern conpty.dll with its adjacent OpenConsole.exe; default: inbox Windows ConPTY")
    options = parser.parse_args()
    require(os.name == "nt", "Native smoke requires Windows ConPTY")
    exe = options.exe.resolve()
    require(exe.is_file(), f"Reader executable not found: {exe}")
    evidence = (options.evidence_dir or Path(".work") / ("native-smoke-" + time.strftime("%Y%m%d-%H%M%S"))).resolve()
    require(not evidence.exists() or not any(evidence.iterdir()), "Evidence directory must be new or empty")
    evidence.mkdir(parents=True, exist_ok=True)
    results = run_smoke(exe, evidence, options.conpty_dll.resolve() if options.conpty_dll else None)
    print(f"Native smoke passed: {len(results['checks'])} checks; evidence: {evidence}")


if __name__ == "__main__":
    try:
        main()
    except (AssertionError, OSError) as error:
        print(f"Native smoke failed: {error}")
        raise SystemExit(1)








