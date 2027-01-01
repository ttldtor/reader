#!/usr/bin/env python3
# Copyright (c) 2027 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Owned Windows Schannel handshake regression checks.

Run python tests/http_windows_loopback.py --client BUILD/reader_http_windows_client.exe
Optional --openssl FILE selects the OpenSSL command (default PATH lookup).
Optional --evidence-dir NEW_DIRECTORY retains logs and a JSON summary.
Requires Python 3, OpenSSL and the built Windows client. Reuses the portable
certificate and TLS fixture helpers from http_tls_loopback.py. All certificates
and keys are temporary. No certificate is installed and no trust setting changes.
Cases cover an untrusted chain, handshake total/connect deadlines, cancellation
during an observed TLS ClientHello, and cancellation before network activity.
Each client has a 15-second watchdog. Every server and owned child is closed.
There is no public network, document access or user state change.
Trusted TLS header/body transfer is qualified separately through explicit manual
client --public-get / --public-header-limit modes. CTest never uses those modes.
Exit 0 pass/help, 1 contract, process or filesystem failure, 2 usage error.

RU: только собственные Windows loopback-проверки Schannel. --client обязателен,
--openssl по умолчанию ищется в PATH, --evidence-dir задаёт новый каталог отчётов.
Временные сертификаты не добавляются в хранилища. Публичная сеть и пользовательские
документы не используются. --help не требует входных данных и не запускает процессы.
Коды 0 — успех/справка, 1 — ошибка, 2 — неверные аргументы.
"""
from __future__ import annotations

import argparse
import contextlib
import json
from pathlib import Path
import shutil
import socket
import sys
import tempfile
import threading
import time

sys.dont_write_bytecode = True
import http_tls_loopback as tls

CLIENT_TIMEOUT_SECONDS = 15


class HandshakeStall:
    """Observe the first TLS record header, then withhold all server TLS bytes."""
    def __init__(self):
        self.stopping = threading.Event()
        self.connected = threading.Event()
        self.header_seen = threading.Event()
        self.connection = None
        self.header = bytearray()
        self.error = None
        self.lock = threading.Lock()
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.listener.settimeout(0.05)
        self.port = self.listener.getsockname()[1]
        self.thread = threading.Thread(target=self.serve, name="owned-schannel-handshake-stall")
        self.thread.start()

    def serve(self):
        connection = None
        try:
            while not self.stopping.is_set():
                try:
                    connection, _ = self.listener.accept()
                    break
                except socket.timeout:
                    continue
            if connection is None:
                return
            self.connected.set()
            connection.settimeout(0.1)
            with self.lock:
                self.connection = connection
            while len(self.header) < 5 and not self.stopping.is_set():
                try:
                    data = connection.recv(5 - len(self.header))
                except socket.timeout:
                    continue
                if not data:
                    return
                self.header.extend(data)
            if len(self.header) == 5:
                self.header_seen.set()
            self.stopping.wait(10)
        except OSError as error:
            self.error = str(error)
        finally:
            if connection is not None:
                with contextlib.suppress(OSError):
                    connection.close()

    def close(self):
        self.stopping.set()
        with contextlib.suppress(OSError):
            self.listener.close()
        with self.lock:
            if self.connection is not None:
                with contextlib.suppress(OSError):
                    self.connection.shutdown(socket.SHUT_RDWR)
        self.thread.join(3)
        tls.require(not self.thread.is_alive(), "Owned Schannel fixture did not stop")

    def __enter__(self):
        return self

    def __exit__(self, *error):
        self.close()


def run(args, work, evidence):
    certificates = tls.make_certificates(args.openssl, work)
    results = []
    with tls.Loopback(certificates) as server:
        started = time.monotonic()
        result = tls.command([args.client, "untrusted", f"https://127.0.0.1:{server.port}/"],
                             CLIENT_TIMEOUT_SECONDS)
        tls.require(server.connected.is_set(), "Untrusted fixture never reached the owned TLS server")
        results.append({"name": "untrusted-certificate", "passed": True, "client": result.stdout.strip(),
                        "elapsed_seconds": time.monotonic() - started,
                        "server_diagnostic": server.server_error})
        print(result.stdout.strip())
        if evidence:
            (evidence / "untrusted-certificate.log").write_text(result.stdout + result.stderr, encoding="utf-8")
    for mode in ("timeout", "connection-timeout", "cancel", "pre-cancel"):
        with HandshakeStall() as server:
            started = time.monotonic()
            result = tls.command([args.client, mode, f"https://127.0.0.1:{server.port}/"],
                                 CLIENT_TIMEOUT_SECONDS)
            if mode == "pre-cancel":
                tls.require(not server.connected.is_set(), "Pre-cancelled HTTPS created a TCP connection")
            else:
                tls.require(server.header_seen.is_set(), f"{mode} did not reach a TLS ClientHello record")
                # The initial TLS record uses a legacy record version even for TLS 1.3.
                tls.require(server.header[0] == 22 and server.header[1] == 3,
                            f"{mode} sent a non-TLS handshake record")
                tls.require(int.from_bytes(server.header[3:5], "big") > 0, "Empty ClientHello record")
            results.append({"name": mode, "passed": True, "client": result.stdout.strip(),
                            "elapsed_seconds": time.monotonic() - started,
                            "first_record_header_hex": server.header.hex()})
            print(result.stdout.strip())
            if evidence:
                (evidence / (mode + ".log")).write_text(result.stdout + result.stderr, encoding="utf-8")
    return {"passed": True, "cases": results, "public_network_used": False,
            "certificate_installation_performed": False, "trust_settings_modified_by_test": False,
            "limits": ["The generated test CA remains untrusted. No private trusted-root override is used.",
                       "Trusted TLS HTTP headers/body and isolated hostname mismatch need separate qualification.",
                       "Manual public robots.txt modes exist in the client and are never invoked here.",
                       "ClientHello record headers prove handshake activity, not the negotiated TLS version."]}


def main():
    tls.configure_output()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--client", type=Path, required=True, help="Built Windows Schannel regression client.")
    parser.add_argument("--openssl", default=shutil.which("openssl"), help="OpenSSL CLI, default PATH lookup.")
    parser.add_argument("--evidence-dir", type=Path, help="New directory for logs and summary.")
    args = parser.parse_args()
    evidence = args.evidence_dir
    try:
        args.client = args.client.resolve()
        tls.require(args.client.is_file(), "Windows client executable does not exist")
        tls.require(args.openssl is not None, "OpenSSL CLI is required")
        if evidence:
            evidence.mkdir(parents=True, exist_ok=False)
        tls.command([args.client, "--help"], 10)
        with tempfile.TemporaryDirectory(prefix="reader-schannel-loopback-") as directory:
            summary = run(args, Path(directory), evidence)
        if evidence:
            (evidence / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        print(f"Passed {len(summary['cases'])} owned Windows Schannel checks.")
        return 0
    except Exception as error:
        print(f"{type(error).__name__}: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
