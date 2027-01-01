// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

// Internal callers: tests/http_windows_loopback.py and explicit manual robots.txt qualification.
// Loopback modes exercise public fetchHttp. Manual public modes require an explicit HTTPS robots.txt URL.
// Prints outcome, media type and byte counts only. No documents, credentials, settings or response files change.
#ifndef NOMINMAX
#  define NOMINMAX
#endif
#include "reader/document.hpp"
#include "reader/http.hpp"
#include <boost/url.hpp>
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <sstream>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>

namespace {
using namespace reader;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::size_t MAX_TEST_BODY = 1024 * 1024;
constexpr std::size_t MINIMAL_HEADER_BUDGET = 8;
constexpr std::string_view HELP = R"(Owned Windows Schannel transport regression client.
Usage: reader_http_windows_client MODE URL
       reader_http_windows_client --public-get URL
       reader_http_windows_client --public-header-limit URL
       reader_http_windows_client --help
MODE is untrusted, timeout, connection-timeout, cancel or pre-cancel.
Modes require an explicit HTTPS localhost/127.0.0.1 URL and never change trust.
Default total/connect budgets are 5000/2000 ms. timeout uses 250 ms total,
connection-timeout uses 150 ms connect, cancel requests stop after 100 ms.
pre-cancel requests stop before fetchHttp. Body budget is 1 MiB.
The two --public-* modes are explicit manual checks. They require HTTPS with
path /robots.txt and no query or credentials. Public budgets are 20000/10000 ms.
--public-get verifies a nonempty text/plain response through the actual TLS and
HTTP parser. --public-header-limit expects the 8-byte header limit to stop parsing.
No public URL is contacted by the automated loopback runner or CTest.
No certificate store, files or global settings are changed. Response content is
never printed. Peer/name verification remains enabled in every mode.
Exit 0 pass/help, 1 contract/transport failure, 2 invalid arguments.
)";

std::string lowercase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(), [](unsigned char ch) {
    return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : static_cast<char>(ch);
  });

  return text;
}

bool nativeCertificateError(std::string_view text, long status) {
  if (text.find(std::to_string(status)) != std::string_view::npos ||
      text.find(std::to_string(static_cast<std::uint32_t>(status))) != std::string_view::npos) {
    return true;
  }

  std::ostringstream hexadecimal;

  hexadecimal << std::hex << static_cast<std::uint32_t>(status);

  return text.find(hexadecimal.str()) != std::string_view::npos;
}

bool expected(std::string_view mode, const ReaderError &error) {
  if (error.code != ErrorCode::IO_ERROR) {
    return false;
  }

  const auto message = lowercase(error.what());

  if (mode == "untrusted") {
    return nativeCertificateError(message, SEC_E_UNTRUSTED_ROOT) || nativeCertificateError(message, SEC_E_CERT_UNKNOWN);
  }

  if (mode == "timeout" || mode == "connection-timeout") {
    return message.find("timed out") != std::string::npos;
  }

  return (mode == "cancel" || mode == "pre-cancel") && message.find("cancel") != std::string::npos;
}

std::string admitUrl(std::string_view value, bool publicMode) {
  const auto normalized = normalizeHttpUrl(value);
  const auto parsed = boost::urls::parse_uri(normalized);

  if (!parsed || parsed->scheme() != "https") {
    throw std::invalid_argument("The TLS test requires an explicit HTTPS URL.");
  }

  if (publicMode) {
    if (parsed->encoded_path() != "/robots.txt" || parsed->has_query() || parsed->has_userinfo()) {
      throw std::invalid_argument("The manual public probe requires /robots.txt without query or credentials.");
    }
  } else if ((parsed->host() != "localhost" && parsed->host() != "127.0.0.1") || !parsed->has_port()) {
    throw std::invalid_argument("Automatic tests require an explicitly selected HTTPS loopback port.");
  }

  return normalized;
}

int publicProbe(std::string_view url, bool headerLimit) {
  HttpLimits limits;

  limits.maxBytes = MAX_TEST_BODY;
  limits.totalTimeoutMs = 20000;
  limits.connectTimeoutMs = 10000;

  if (headerLimit) {
    limits.maxHeaderBytes = MINIMAL_HEADER_BUDGET;

    try {
      static_cast<void>(fetchHttp(url, limits));
    } catch (const ReaderError &error) {
      if (error.code == ErrorCode::LIMIT_EXCEEDED) {
        std::cout << "Passed explicit public HTTPS header budget.\n";

        return 0;
      }

      throw;
    }

    throw std::runtime_error("The explicit public HTTPS header budget was not enforced.");
  }

  const auto response = fetchHttp(url, limits);
  const auto effective = boost::urls::parse_uri(response.url);

  if (!effective || effective->scheme() != "https" || effective->encoded_path() != "/robots.txt" ||
      response.body.empty() || response.mediaType != "text/plain") {
    throw std::runtime_error("The explicit public HTTPS response did not satisfy the robots.txt fixture contract.");
  }

  std::cout << "Passed explicit public HTTPS GET, media_type=" << response.mediaType
            << ", bytes=" << response.body.size() << '\n';

  return 0;
}
} // namespace

int main(int argc, char **argv) {
  if (argc == 2 && std::string_view(argv[1]) == "--help") {
    std::cout << HELP;

    return 0;
  }

  if (argc != 3) {
    std::cerr << HELP;

    return 2;
  }

  const std::string_view mode(argv[1]);
  const bool publicMode = mode == "--public-get" || mode == "--public-header-limit";
  constexpr std::array MODES{"untrusted", "timeout", "connection-timeout", "cancel", "pre-cancel"};

  if (!publicMode && std::ranges::find(MODES, mode) == MODES.end()) {
    std::cerr << "Invalid Windows TLS test mode.\n";

    return 2;
  }

  try {
    const auto url = admitUrl(argv[2], publicMode);
    const auto started = Clock::now();

    if (publicMode) {
      return publicProbe(url, mode == "--public-header-limit");
    }

    HttpLimits limits;

    limits.maxBytes = MAX_TEST_BODY;
    limits.totalTimeoutMs = mode == "timeout" ? 250 : 5000;
    limits.connectTimeoutMs = mode == "connection-timeout" ? 150 : 2000;

    std::stop_source cancellation;
    std::jthread stopper;

    if (mode == "pre-cancel") {
      cancellation.request_stop();
    } else if (mode == "cancel") {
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
    std::string rejection;

    try {
      static_cast<void>(fetchHttp(url, limits, cancellation.get_token()));
    } catch (const ReaderError &error) {
      if (!expected(mode, error)) {
        throw;
      }

      rejection = error.what();
      failed = true;
    }

    if (!failed) {
      throw std::runtime_error("Windows TLS unexpectedly accepted the negative fixture.");
    }

    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started);

    if (mode != "untrusted" && elapsed >= 1500ms) {
      throw std::runtime_error("Windows TLS deadline or cancellation exceeded the bounded test interval.");
    }

    std::cout << "Passed Windows TLS " << mode << " in " << elapsed.count() << " ms, native_failure=" << rejection
              << '\n';

    return 0;
  } catch (const std::invalid_argument &error) {
    std::cerr << error.what() << '\n';

    return 2;
  } catch (const ReaderError &error) {
    std::cerr << error.what() << '\n';

    return error.code == ErrorCode::INVALID_DOCUMENT ? 2 : 1;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
