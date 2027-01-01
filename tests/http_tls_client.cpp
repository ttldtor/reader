// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

// Internal caller: tests/http_tls_loopback.py. Input is one owned localhost server.
// Output is a pass/fail line. ReaderError failures are checked by mode; no files are written.
#include "../src/http_mbedtls.hpp"
#include "reader/document.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

namespace {
using namespace reader;
using namespace reader::http_detail;
using namespace std::chrono_literals;
constexpr std::size_t MAX_RESPONSE_BYTES = 128 * 1024;
constexpr long TOTAL_TIMEOUT_MS = 10000;
constexpr long CONNECTION_TIMEOUT_MS = 5000;

constexpr std::string_view HELP = R"(Linux TLS loopback client for Reader regression tests.
Usage: reader_http_tls_client MODE HOST PORT CA_FILE
       reader_http_tls_client --help
MODE is ok, handshake, certificate-failure, system-failure, protocol-failure,
timeout, connection-timeout, cancel, body-cancel, truncated, or invalid-ca.
HOST must be localhost or 127.0.0.1. PORT is 1..65535. CA_FILE is a test
CA certificate, except system-failure uses Reader's configured/system roots.
Defaults are a 10000 ms total budget and 5000 ms connection budget.
The timeout mode uses 250 ms total, connection-timeout uses 200 ms connect,
and cancel requests stop after 100 ms (body-cancel uses 300 ms). No persistent files or settings change.
Only the explicitly selected owned loopback server is contacted.
Exit 0 pass/help, 1 failed contract, 2 invalid arguments.
)";

long number(std::string_view value) {
  long result{};
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);

  if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
    throw std::invalid_argument("Invalid port.");
  }

  return result;
}

bool contains(std::string text, std::string_view needle) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : static_cast<char>(ch);
  });

  return text.find(needle) != std::string::npos;
}

void exchange(Transport &transport) {
  constexpr std::string_view REQUEST = "GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n";
  auto pending = REQUEST;

  while (!pending.empty()) {
    const auto count = transport.writeSome({pending.data(), pending.size()});

    if (count == 0 || count > pending.size()) {
      throw std::runtime_error("TLS request made no valid write progress.");
    }

    pending.remove_prefix(count);
  }

  std::string received;
  std::array<char, 4096> buffer{};

  for (;;) {
    const auto count = transport.readSome(buffer);

    if (count == 0) {
      break;
    }

    if (count > buffer.size() || received.size() + count > MAX_RESPONSE_BYTES) {
      throw std::runtime_error("TLS test response exceeded its budget.");
    }

    received.append(buffer.data(), count);
  }

  if (!received.starts_with("HTTP/1.1 200 OK\r\n") || received.find("\r\n\r\nTLS LOOPBACK OK\n") == std::string::npos) {
    throw std::runtime_error("TLS test did not receive the original complete response.");
  }
}

bool expectedFailure(std::string_view mode, const ReaderError &error) {
  if (error.code != ErrorCode::IO_ERROR) {
    return false;
  }

  if (mode == "certificate-failure" || mode == "system-failure") {
    return contains(error.what(), "certificate") || contains(error.what(), "x509");
  }

  if (mode == "timeout" || mode == "connection-timeout") {
    return contains(error.what(), "timed out") || contains(error.what(), "deadline");
  }

  if (mode == "cancel" || mode == "body-cancel") {
    return contains(error.what(), "cancel");
  }

  if (mode == "truncated") {
    return contains(error.what(), "eof") || contains(error.what(), "close notification");
  }

  if (mode == "invalid-ca") {
    return contains(error.what(), "trust");
  }

  if (mode == "protocol-failure") {
    return !contains(error.what(), "timed out") && !contains(error.what(), "cancel");
  }

  return false;
}
} // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--help") {
    std::cout << HELP;

    return 0;
  }

  if (argc != 5) {
    std::cerr << HELP;

    return 2;
  }

  const std::string mode(argv[1]);
  const std::string host(argv[2]);
  constexpr std::array MODES{"ok",
                             "handshake",
                             "certificate-failure",
                             "system-failure",
                             "protocol-failure",
                             "timeout",
                             "connection-timeout",
                             "cancel",
                             "body-cancel",
                             "truncated",
                             "invalid-ca"};

  if (std::ranges::find(MODES, mode) == MODES.end() || (host != "localhost" && host != "127.0.0.1")) {
    std::cerr << "Invalid loopback mode or host.\n";

    return 2;
  }

  try {
    constexpr long MAX_TCP_PORT = 65535;
    const auto port = number(argv[3]);

    if (port < 1 || port > MAX_TCP_PORT) {
      std::cerr << "Invalid loopback port.\n";

      return 2;
    }

    std::stop_source cancellation;
    const auto started = Clock::now();
    const auto total = mode == "timeout" ? 250ms : std::chrono::milliseconds(TOTAL_TIMEOUT_MS);
    const auto connection = mode == "connection-timeout" ? 200ms : std::chrono::milliseconds(CONNECTION_TIMEOUT_MS);
    Control control{started + total, cancellation.get_token(), connection};
    std::jthread stopper;

    if (mode == "cancel" || mode == "body-cancel") {
      stopper = std::jthread([&] {
        std::this_thread::sleep_for(mode == "body-cancel" ? 300ms : 100ms);
        cancellation.request_stop();
      });
    }

    bool failed{};

    try {
      const Endpoint endpoint{host, argv[3], host + ":" + argv[3], "/", true};
      auto transport = mode == "system-failure" ? connectMbedTls(endpoint, control)
                                                : connectMbedTls(endpoint, control, std::filesystem::path(argv[4]));

      if (mode != "handshake") {
        exchange(*transport);
      }
    } catch (const ReaderError &error) {
      if (!expectedFailure(mode, error)) {
        throw;
      }

      failed = true;
    }

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started);

    const bool expectSuccess = mode == "ok" || mode == "handshake";

    if ((expectSuccess && failed) || (!expectSuccess && !failed)) {
      throw std::runtime_error("TLS outcome did not match the selected mode.");
    }

    if ((mode == "cancel" || mode == "body-cancel" || mode == "connection-timeout") && elapsed >= 1500ms) {
      throw std::runtime_error("TLS cancellation or connection deadline exceeded its bounded test interval.");
    }

    std::cout << "Passed TLS " << mode << " in " << elapsed.count() << " ms.\n";

    return 0;
  } catch (const std::invalid_argument &error) {
    std::cerr << error.what() << '\n';

    return 2;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
