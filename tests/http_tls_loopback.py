#!/usr/bin/env python3
# Copyright (c) 2027 ttldtor.
# SPDX-License-Identifier: BSL-1.0
"""Owned TLS loopback regression checks for the Linux Mbed TLS transport.

Run python tests/http_tls_loopback.py --client BUILD/reader_http_tls_client
Optional --openssl FILE selects the OpenSSL command (default PATH lookup).
Optional --evidence-dir NEW_DIRECTORY retains logs and a JSON summary.
--skip-system-ca omits Linux default-trust detection for native Windows adapter
checks. The default executes every case. Python 3, OpenSSL and the built client
are required. Temporary root/leaf keys and certificates are generated locally,
never installed or retained. Only owned localhost listeners and child processes
are started. There is no public network, user state or global trust-store change.
Client calls have a 15-second watchdog. Servers stop and join after each case.
Exit 0 pass/help, 1 contract, process, TLS or filesystem failure, 2 usage error.

RU: проверка TLS только на собственных loopback-серверах. --client обязателен,
--openssl по умолчанию ищется в PATH, --evidence-dir задаёт новый каталог отчётов.
--skip-system-ca нужен лишь для проверки адаптера в Windows, штатный Linux-прогон
включает все случаи. Временные ключи и сертификаты удаляются, системное доверие
и пользовательское состояние не меняются. Коды 0 — успех/справка, 1 — ошибка,
2 — неверные аргументы. --help не требует входных файлов и не запускает процессы.
"""
from __future__ import annotations

import argparse
import contextlib
import json
import os
from pathlib import Path
import shutil
import socket
import ssl
import subprocess
import sys
import tempfile
import threading
import time
import warnings

CLIENT_TIMEOUT_SECONDS = 15
SERVER_JOIN_SECONDS = 3
BODY = b"TLS LOOPBACK OK\n"
RESPONSE = b"HTTP/1.1 200 OK\r\nContent-Length: " + str(len(BODY)).encode("ascii") + b"\r\nConnection: close\r\n\r\n" + BODY


def require(condition, message):
    if not condition:
        raise AssertionError(message)


def command(arguments, timeout=20):
    options = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
    result = subprocess.run([str(value) for value in arguments], capture_output=True, text=True,
                            timeout=timeout, **options)
    require(result.returncode == 0, f"Owned command failed ({result.returncode}): {result.stderr}")
    return result


def make_certificates(openssl, directory):
    """Use the established command to create isolated certificates, never a custom signer."""
    config = directory / "request.cnf"
    config.write_text("[req]\ndistinguished_name=dn\nprompt=no\n[dn]\nCN=Reader TLS loopback\n", encoding="ascii")
    root_key = directory / "root.key"
    ca = directory / "ca.pem"
    key = directory / "server.key"
    csr = directory / "server.csr"
    certificate = directory / "server.pem"
    extensions = directory / "server.ext"
    extensions.write_text("basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
                          "extendedKeyUsage=serverAuth\nsubjectAltName=DNS:localhost,IP:127.0.0.1\n", encoding="ascii")
    command([openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-sha256", "-days", "2",
             "-config", config, "-subj", "/CN=Reader TLS test root", "-addext", "basicConstraints=critical,CA:TRUE",
             "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-keyout", root_key, "-out", ca])
    command([openssl, "req", "-new", "-newkey", "ec", "-pkeyopt", "ec_paramgen_curve:prime256v1",
             "-nodes", "-sha256", "-config", config,
             "-subj", "/CN=localhost", "-keyout", key, "-out", csr])
    command([openssl, "x509", "-req", "-in", csr, "-CA", ca, "-CAkey", root_key, "-CAcreateserial",
             "-days", "2", "-sha256", "-extfile", extensions, "-out", certificate])
    wrong_extensions = directory / "wrong.ext"
    wrong_extensions.write_text("basicConstraints=critical,CA:FALSE\n"
                                "keyUsage=critical,digitalSignature\n"
                                "extendedKeyUsage=serverAuth\nsubjectAltName=DNS:wrong.invalid\n", encoding="ascii")
    wrong = directory / "wrong.pem"
    command([openssl, "x509", "-req", "-in", csr, "-CA", ca, "-CAkey", root_key, "-CAserial", directory / "ca.srl",
             "-days", "2", "-sha256", "-extfile", wrong_extensions, "-out", wrong])
    rsa_key = directory / "rsa-server.key"
    rsa_csr = directory / "rsa-server.csr"
    rsa_certificate = directory / "rsa-server.pem"
    command([openssl, "req", "-new", "-newkey", "rsa:2048", "-nodes", "-sha256", "-config", config,
             "-subj", "/CN=localhost", "-keyout", rsa_key, "-out", rsa_csr])
    command([openssl, "x509", "-req", "-in", rsa_csr, "-CA", ca, "-CAkey", root_key,
             "-CAserial", directory / "ca.srl", "-days", "2", "-sha256", "-extfile", extensions,
             "-out", rsa_certificate])
    # The same test key is also issued a deliberately expired leaf for date verification.
    (directory / "index.txt").write_text("", encoding="ascii")
    (directory / "serial").write_text("0100\n", encoding="ascii")
    (directory / "issued").mkdir()
    ca_config = directory / "ca.cnf"
    prefix = directory.as_posix()
    ca_config.write_text(
        "[ca]\ndefault_ca=local\n[local]\n"
        f"database={prefix}/index.txt\nserial={prefix}/serial\nnew_certs_dir={prefix}/issued\n"
        f"private_key={prefix}/root.key\ncertificate={prefix}/ca.pem\n"
        "default_md=sha256\ndefault_days=2\npolicy=policy\nx509_extensions=server\n"
        "[policy]\ncommonName=supplied\n[server]\n"
        "basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\n"
        "extendedKeyUsage=serverAuth\nsubjectAltName=DNS:localhost,IP:127.0.0.1\n", encoding="utf-8")
    expired = directory / "expired.pem"
    command([openssl, "ca", "-batch", "-notext", "-config", ca_config, "-in", csr,
             "-startdate", "20200101000000Z", "-enddate", "20210101000000Z", "-out", expired])
    invalid = directory / "invalid-ca.pem"
    invalid.write_text("This test file contains no certificate.\n", encoding="ascii")
    return {"ca": ca, "key": key, "certificate": certificate, "expired": expired, "wrong": wrong, "invalid": invalid, "rsa_key": rsa_key, "rsa_certificate": rsa_certificate}


class Loopback:
    """Own exactly one listener and connection, with bounded shutdown."""
    def __init__(self, certificates, behavior="normal", version=None, expired=False):
        self.stopping = threading.Event()
        self.connected = threading.Event()
        self.request_received = threading.Event()
        self.connection = None
        self.negotiated = None
        self.server_error = None
        self.behavior = behavior
        self.lock = threading.Lock()
        self.listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.listener.bind(("127.0.0.1", 0))
        self.listener.listen(1)
        self.listener.settimeout(0.05)
        self.port = self.listener.getsockname()[1]
        self.context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.context.minimum_version = ssl.TLSVersion.TLSv1_2
        if version is not None:
            with warnings.catch_warnings():
                warnings.simplefilter("ignore", DeprecationWarning)
                self.context.minimum_version = version
                self.context.maximum_version = version
            if version == ssl.TLSVersion.TLSv1_1:
                self.context.set_ciphers("DEFAULT:@SECLEVEL=0")
        self.context.set_alpn_protocols(["http/1.1"])
        certificate_name = ("rsa_certificate" if behavior == "rsa" else "expired" if expired
                            else "wrong" if behavior == "wrong-name" else "certificate")
        key_name = "rsa_key" if behavior == "rsa" else "key"
        self.context.load_cert_chain(certificates[certificate_name], certificates[key_name])
        self.thread = threading.Thread(target=self.serve, name="owned-tls-loopback")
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
            connection.settimeout(2)
            with self.lock:
                self.connection = connection
            if self.behavior == "handshake-stall":
                self.stopping.wait(5)
                return
            connection = self.context.wrap_socket(connection, server_side=True)
            with self.lock:
                self.connection = connection
            self.negotiated = connection.version()
            request = bytearray()
            while b"\r\n\r\n" not in request:
                chunk = connection.recv(4096)
                if not chunk:
                    return
                request.extend(chunk)
                require(len(request) <= 8192, "Owned TLS request exceeded its fixture limit")
            self.request_received.set()
            if self.behavior == "body-stall":
                self.stopping.wait(5)
                return
            response = RESPONSE
            if self.behavior == "truncate":
                response = b"HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n" + BODY
            # Deliberate fragmentation exercises repeated transport operations.
            for offset in range(0, len(response), 7):
                connection.sendall(response[offset:offset + 7])
            if self.behavior == "truncate":
                descriptor = connection.detach()
                socket.close(descriptor)
                return
            connection.settimeout(0.3)
            try:
                connection.unwrap()
            except (OSError, ssl.SSLError):
                # close_notify was sent; the client may close without sending its own.
                pass
        except (OSError, ssl.SSLError) as error:
            self.server_error = str(error)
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
        self.thread.join(SERVER_JOIN_SECONDS)
        require(not self.thread.is_alive(), "Owned TLS server failed to stop")

    def __enter__(self):
        return self

    def __exit__(self, *error):
        self.close()


class OpenSslLoopback:
    """Own a TLS 1.2 RSA server whose advertised signature scheme is explicit."""
    def __init__(self, openssl, certificates):
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as reservation:
            reservation.bind(("127.0.0.1", 0))
            self.port = reservation.getsockname()[1]
        options = {"creationflags": subprocess.CREATE_NO_WINDOW} if os.name == "nt" else {}
        self.arguments = [str(openssl), "s_server", "-accept", f"127.0.0.1:{self.port}",
                          "-cert", str(certificates["rsa_certificate"]), "-key", str(certificates["rsa_key"]),
                          "-tls1_2", "-sigalgs", "rsa_pkcs1_sha256", "-www", "-naccept", "2", "-state"]
        self.process = subprocess.Popen(self.arguments, stdin=subprocess.DEVNULL,
                                        stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, **options)
        self.log = ""
        try:
            # One successful TCP probe consumes the first accept. Only the test client uses TLS.
            ready = False
            deadline = time.monotonic() + 5
            while self.process.poll() is None and time.monotonic() < deadline:
                with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as probe:
                    probe.settimeout(0.1)
                    if probe.connect_ex(("127.0.0.1", self.port)) == 0:
                        ready = True
                        break
                time.sleep(0.02)
            require(ready, "Owned OpenSSL TLS server did not start")
        except BaseException:
            self.close()
            raise

    def close(self):
        if self.process.poll() is None:
            self.process.terminate()
        try:
            self.log, _ = self.process.communicate(timeout=3)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.log, _ = self.process.communicate(timeout=3)

    def __enter__(self):
        return self

    def __exit__(self, *error):
        self.close()


def run(args, work, evidence):
    certificates = make_certificates(args.openssl, work)
    cases = [
        ("tls12-valid", "ok", "localhost", "normal", ssl.TLSVersion.TLSv1_2, False),
        ("tls13-valid", "ok", "localhost", "normal", ssl.TLSVersion.TLSv1_3, False),
        ("tls13-rsa-valid", "ok", "localhost", "rsa", ssl.TLSVersion.TLSv1_3, False),
        ("wrong-hostname", "certificate-failure", "127.0.0.1", "wrong-name", None, False),
        ("expired-leaf", "certificate-failure", "127.0.0.1", "normal", None, True),
        ("tls11-rejected", "protocol-failure", "127.0.0.1", "normal", ssl.TLSVersion.TLSv1_1, False),
        ("total-handshake-timeout", "timeout", "127.0.0.1", "handshake-stall", None, False),
        ("connection-handshake-timeout", "connection-timeout", "127.0.0.1", "handshake-stall", None, False),
        ("handshake-cancel", "cancel", "127.0.0.1", "handshake-stall", None, False),
        ("body-cancel", "body-cancel", "127.0.0.1", "body-stall", None, False),
        ("body-total-timeout", "timeout", "127.0.0.1", "body-stall", None, False),
        ("unauthenticated-eof", "truncated", "127.0.0.1", "truncate", None, False),
        ("invalid-trust-file", "invalid-ca", "127.0.0.1", "normal", None, False),
    ]
    if not args.skip_system_ca:
        cases.append(("unknown-system-ca", "system-failure", "127.0.0.1", "normal", None, False))
    results = []
    for label, mode, host, behavior, version, expired in cases:
        with Loopback(certificates, behavior, version, expired) as server:
            ca_file = certificates["invalid"] if mode == "invalid-ca" else certificates["ca"]
            started = time.monotonic()
            result = command([args.client, mode, host, server.port, ca_file], CLIENT_TIMEOUT_SECONDS)
            if mode != "invalid-ca":
                require(server.connected.is_set(), f"{label} never reached the owned server")
            else:
                require(not server.connected.is_set(), "Invalid trust file caused network I/O")
            if behavior == "body-stall":
                require(server.request_received.is_set(), f"{label} never reached the post-handshake body stage")
            if mode == "ok":
                expected_version = "TLSv1.2" if version == ssl.TLSVersion.TLSv1_2 else "TLSv1.3"
                require(server.negotiated == expected_version, f"{label} negotiated {server.negotiated}")
            record = {"name": label, "passed": True, "elapsed_seconds": time.monotonic() - started,
                      "negotiated": server.negotiated, "client": result.stdout.strip(),
                      "server_diagnostic": server.server_error}
            results.append(record)
            print(result.stdout.strip())
            if evidence:
                (evidence / (label + ".log")).write_text(result.stdout + result.stderr, encoding="utf-8")
    with OpenSslLoopback(args.openssl, certificates) as server:
        started = time.monotonic()
        result = command([args.client, "handshake", "localhost", server.port, certificates["ca"]],
                         CLIENT_TIMEOUT_SECONDS)
    results.append({"name": "tls12-rsa-pkcs1-valid", "passed": True,
                    "elapsed_seconds": time.monotonic() - started, "client": result.stdout.strip(),
                    "server_protocol": "TLSv1.2", "server_signature_algorithms": ["rsa_pkcs1_sha256"]})
    print(result.stdout.strip())
    if evidence:
        (evidence / "tls12-rsa-pkcs1-valid.log").write_text(result.stdout + result.stderr + server.log,
                                                          encoding="utf-8")
    return {"passed": True, "cases": results,
            "system_ca_case": "omitted by explicit flag" if args.skip_system_ca else "included",
            "limits": "Loopback TLS stream contracts only. HTTP parser semantics and production system roots require separate qualification."}


def configure_output():
    # Keep bilingual help intact when CTest captures a legacy Windows pipe.
    if not sys.stdout.isatty() and hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")


def main():
    configure_output()
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--client", type=Path, required=True, help="Built reader_http_tls_client executable.")
    parser.add_argument("--openssl", default=shutil.which("openssl"), help="OpenSSL CLI, default PATH lookup.")
    parser.add_argument("--evidence-dir", type=Path, help="New directory for logs and summary.")
    parser.add_argument("--skip-system-ca", action="store_true", help="Omit Linux system trust discovery for a Windows native adapter check.")
    args = parser.parse_args()
    evidence = args.evidence_dir
    try:
        require(args.openssl is not None, "OpenSSL CLI is required")
        args.client = args.client.resolve()
        require(args.client.is_file(), "TLS client executable does not exist")
        if evidence:
            evidence.mkdir(parents=True, exist_ok=False)
        command([args.client, "--help"], 10)
        with tempfile.TemporaryDirectory(prefix="reader-tls-loopback-") as directory:
            summary = run(args, Path(directory), evidence)
        if evidence:
            (evidence / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
        print(f"Passed {len(summary['cases'])} owned TLS loopback checks.")
        return 0
    except Exception as error:
        print(f"{type(error).__name__}: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
