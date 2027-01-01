// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

// Internal caller: tests/http_windows_loopback.py and explicit HTTPS qualification.
// Inputs select an original loopback fixture or a caller-selected public URL.
// Prints outcome/elapsed bytes, never response content. No persistent files are written.
#include "reader/http.hpp"
#include "reader/document.hpp"
#include "../src/http_transport.hpp"
#include <boost/url.hpp>
#include <array>
#include <chrono>
#include <iostream>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

namespace {
using namespace reader;
using namespace reader::http_detail;
using namespace std::chrono_literals;
constexpr std::size_t MAX_TEST_BODY = 1024 * 1024;
constexpr std::size_t TEST_HEADER_BUDGET = 256;
constexpr std::string_view HELP = R"(Owned Windows HTTP transport test client.
Usage: reader_http_windows_client MODE URL [--native-http]
       reader_http_windows_client --help
MODE is ok, untrusted, timeout, connection-timeout, cancel or header-limit.
Default total/connect budgets are 5000/2000 ms. timeout uses 250 ms total,
connection-timeout uses 150 ms connect, cancel requests stop after 100 ms.
header-limit uses a 256 byte header budget. Body budget is 1 MiB.
--native-http selects the internal Windows backend for an explicitly selected
HTTP localhost/127.0.0.1 fixture. Production plaintext HTTP uses Beast.
The default calls public fetchHttp and can qualify a caller-selected HTTPS URL.
Writes no files or settings, and prints no response content.
Exit 0 pass/help, 1 contract/transport failure, 2 invalid arguments.
)";

std::size_t nativeFetch(std::string_view value, const HttpLimits &limits, std::stop_token stop) {
  const auto normalized = normalizeHttpUrl(value);
  const auto parsed = boost::urls::parse_uri(normalized).value();

  if (parsed.scheme() != "http" || (parsed.host() != "127.0.0.1" && parsed.host() != "localhost")) {
    throw std::invalid_argument("Native fixture mode requires an explicit HTTP loopback URL.");
  }

  Endpoint endpoint{std::string(parsed.host()), parsed.has_port() ? std::string(parsed.port()) : "80",
                    std::string(parsed.encoded_authority()), std::string(parsed.encoded_target()), false};
  Control control{Clock::now() + std::chrono::milliseconds(limits.totalTimeoutMs), stop,
                  std::chrono::milliseconds(limits.connectTimeoutMs)};
  auto response = requestWindows(endpoint, control, limits.maxHeaderBytes);
  std::array<char, 4096> bytes{};
  std::size_t count{};

  for (;;) {
    const auto size = response.body->readSome(bytes);

    if (!size) {
      break;
    }

    if (size > limits.maxBytes - count) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Native fixture body limit exceeded.");
    }

    count += size;
  }

  return count;
}

bool expected(std::string_view mode, const ReaderError &error) {
  const std::string_view message(error.what());

  if (mode == "header-limit") {
    return error.code == ErrorCode::LIMIT_EXCEEDED;
  }

  if (error.code != ErrorCode::IO_ERROR) {
    return false;
  }

  if (mode == "untrusted") {
    return message.find("12175") != std::string_view::npos;
  }

  if (mode == "timeout" || mode == "connection-timeout") {
    return message.find("timed out") != std::string_view::npos || message.find("12002") != std::string_view::npos;
  }

  return mode == "cancel" && message.find("cancel") != std::string_view::npos;
}
} // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--help") {
    std::cout << HELP;

    return 0;
  }

  if (argc < 3 || argc > 4 || (argc == 4 && std::string_view(argv[3]) != "--native-http")) {
    std::cerr << HELP;

    return 2;
  }

  const std::string_view mode(argv[1]);

  if (mode != "ok" && mode != "untrusted" && mode != "timeout" && mode != "connection-timeout" &&
      mode != "cancel" && mode != "header-limit") {
    return 2;
  }

  try {
    HttpLimits limits;

    limits.maxBytes = MAX_TEST_BODY;
    limits.totalTimeoutMs = mode == "timeout" ? 250 : 5000;
    limits.connectTimeoutMs = mode == "connection-timeout" ? 150 : 2000;

    if (mode == "header-limit") {
      limits.maxHeaderBytes = TEST_HEADER_BUDGET;
    }

    const auto started = Clock::now();
    std::stop_source cancellation;
    std::jthread stopper;

    if (mode == "cancel") {
      stopper = std::jthread([&](std::stop_token finished) {
        const auto due = Clock::now() + 100ms;

        while (!finished.stop_requested() && Clock::now() < due) {
          std::this_thread::sleep_for(10ms);
        }

        if (!finished.stop_requested()) {
          cancellation.request_stop();
        }
      });
    }

    bool failed{};
    std::size_t bytes{};

    try {
      bytes = argc == 4 ? nativeFetch(argv[2], limits, cancellation.get_token())
                        : fetchHttp(argv[2], limits, cancellation.get_token()).body.size();
    } catch (const ReaderError &error) {
      if (!expected(mode, error)) {
        throw;
      }

      failed = true;
    }

    if ((mode == "ok") == failed) {
      throw std::runtime_error("Transport result did not match the selected mode.");
    }

    std::cout << "Windows HTTP contract passed, bytes=" << bytes
              << ", elapsed_ms=" << std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started).count()
              << '\n';

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
