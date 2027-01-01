// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

// Internal caller: reader_http_tests. Owns one loopback server and temporary files; no external network.
#include "reader/document.hpp"
#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif

#include "reader/http.hpp"
#include <array>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <thread>
#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <sys/select.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

namespace {
using namespace reader;
using namespace std::chrono_literals;
#ifdef _WIN32
using Socket = SOCKET;
constexpr auto BAD_SOCKET = INVALID_SOCKET;
#else
using Socket = int;
constexpr auto BAD_SOCKET = -1;
#endif

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void closeSocket(Socket socket) noexcept {
#ifdef _WIN32
  closesocket(socket);
#else
  ::close(socket);
#endif
}

void sendBytes(Socket socket, std::string_view bytes) {
  while (!bytes.empty()) {
#ifdef _WIN32
    const auto count = ::send(socket, bytes.data(), static_cast<int>(bytes.size()), 0);
#else
    const auto count = ::send(socket, bytes.data(), bytes.size(), MSG_NOSIGNAL);
#endif
    if (count <= 0) {
      return;
    }

    bytes.remove_prefix(static_cast<std::size_t>(count));
  }
}

class Server {
public:
  Server() {
#ifdef _WIN32
    WSADATA data{};

    check(WSAStartup(MAKEWORD(2, 2), &data) == 0, "WSAStartup failed");
#endif
    listener_ = ::socket(AF_INET, SOCK_STREAM, 0);
    check(listener_ != BAD_SOCKET, "Cannot create fixture socket");
    sockaddr_in address{};

    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    check(::bind(listener_, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) == 0,
          "Cannot bind fixture socket");
    check(::listen(listener_, 8) == 0, "Cannot listen on fixture socket");
#ifdef _WIN32
    int length = sizeof(address);
#else
    socklen_t length = sizeof(address);
#endif
    check(::getsockname(listener_, reinterpret_cast<sockaddr *>(&address), &length) == 0,
          "Cannot query fixture socket");
    base_ = "http://127.0.0.1:" + std::to_string(ntohs(address.sin_port));
    worker_ = std::jthread([this](std::stop_token stop) {
      run(stop);
    });
  }

  ~Server() {
    worker_.request_stop();
    worker_.join();
    closeSocket(listener_);
#ifdef _WIN32
    WSACleanup();
#endif
  }

  std::string url(std::string_view path) const {
    return base_ + std::string(path);
  }

private:
  void handle(Socket client) {
#ifdef _WIN32
    const DWORD timeout = 1000;

    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeout), sizeof(timeout));
#else
    const timeval timeout{1, 0};

    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
#endif
    std::string request;
    std::array<char, 1024> buffer{};

    while (request.size() <= 8192 && request.find("\r\n\r\n") == std::string::npos) {
      const auto count = ::recv(client, buffer.data(), static_cast<int>(buffer.size()), 0);

      if (count <= 0) {
        return;
      }

      request.append(buffer.data(), static_cast<std::size_t>(count));
    }

    const auto end = request.find(' ', 4);
    const auto path = request.substr(4, end - 4);
    std::string status = "200 OK";
    std::string headers;
    std::string body = std::string("A\0B", 3);

    if (path == "/chunked" || path == "/chunked-redirect") {
      const auto redirect = path == "/chunked-redirect";
      const auto prefix = redirect ? "HTTP/1.1 302 Found\r\nLocation: /binary\r\n"
                                   : "HTTP/1.1 200 OK\r\nContent-Type: application/octet-stream\r\n";
      const auto bodyBytes = redirect ? std::string("abc") : std::string("A\0B", 3);
      const auto trailer = redirect ? std::string(96, 't') : std::string("ok");

      sendBytes(client, std::string(prefix) + "Transfer-Encoding: chunked\r\nConnection: close\r\n\r\n3\r\n" +
                          bodyBytes + "\r\n0\r\nX-Trailer: " + trailer + "\r\n\r\n");

      return;
    }

    if (path == "/interim") {
      sendBytes(client, "HTTP/1.1 103 Early Hints\r\nX-Interim: " + std::string(180, 'x') + "\r\n\r\n");
    }

    if (path == "/close-body") {
      sendBytes(client, std::string("HTTP/1.0 200 OK\r\nContent-Type: application/octet-stream\r\n\r\n") + body);

      return;
    }

    if (path == "/timed-redirect") {
      std::this_thread::sleep_for(150ms);
      status = "302 Found";
      headers = "Location: /delayed\r\n";
    } else if (path == "/redirect") {
      status = "302 Found";
      headers = "Location: /binary\r\n";
      body = "discarded redirect body";
    } else if (path == "/loop") {
      status = "302 Found";
      headers = "Location: /loop\r\n";
    } else if (path == "/credentials") {
      status = "302 Found";
      headers = "Location: http://username:secret@localhost/resource\r\n";
    } else if (path == "/file") {
      status = "302 Found";
      headers = "Location: file:///etc/passwd\r\n";
    } else if (path == "/stream") {
      body.assign(128 * 1024, 's');
    } else if (path == "/large") {
      body.assign(8192, 'x');
    } else if (path == "/headers") {
      headers = "X-Fixture: " + std::string(8192, 'x') + "\r\n";
    } else if (path == "/encoding") {
      headers = "Content-Encoding: gzip\r\n";
    } else if (path == "/auth") {
      status = "401 Unauthorized";
    } else if (path == "/restricted") {
      status = "403 Forbidden";
    } else if (path == "/partial") {
      status = "206 Partial Content";
    } else if (path == "/broken") {
      sendBytes(client, "HTTP/1.1 200 OK\r\nContent-Length: 100\r\nConnection: close\r\n\r\nshort");

      return;
    } else if (path == "/delayed") {
      std::this_thread::sleep_for(150ms);
    }

    sendBytes(client, "HTTP/1.1 " + status + "\r\nContent-Type: APPLICATION/OCTET-STREAM; x=test\r\n" + headers +
                        "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
  }

  void run(std::stop_token stop) noexcept {
    try {
      while (!stop.stop_requested()) {
        fd_set read;

        FD_ZERO(&read);
        FD_SET(listener_, &read);
        timeval wait{0, 20000};
        const auto ready = ::select(static_cast<int>(listener_ + 1), &read, nullptr, nullptr, &wait);

        if (ready <= 0) {
          continue;
        }

        const auto client = ::accept(listener_, nullptr, nullptr);

        if (client == BAD_SOCKET) {
          continue;
        }

        try {
          handle(client);
        } catch (...) {
          closeSocket(client);
          throw;
        }

        closeSocket(client);
      }
    } catch (...) {
      // A broken fixture causes an ordinary client timeout rather than escaping a worker thread.
    }
  }

  Socket listener_{BAD_SOCKET};
  std::string base_;
  std::jthread worker_;
};

struct Fixture {
  std::filesystem::path root;

  Fixture() {
    root = std::filesystem::temp_directory_path() /
           ("reader-http-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    check(std::filesystem::create_directory(root), "Cannot create owned fixture directory");
  }

  ~Fixture() {
    std::error_code error;

    std::filesystem::remove_all(root, error);
  }
};

template <class Function> void rejects(Function function, const char *message) {
  try {
    function();
  } catch (const ReaderError &) {
    return;
  }

  throw std::runtime_error(message);
}

void urls() {
  check(normalizeHttpUrl("HTTPS://Example.COM:443/a/../b?x=1#fragment") == "https://example.com/b?x=1",
        "URL normalization changed");
  check(resolveHttpUrl("https://example.com/a/b", "../feed?q=x") == "https://example.com/feed?q=x",
        "Relative URL resolution changed");
  check(resolveHttpUrl("https://example.com/a/b", "?q=x") == "https://example.com/a/b?q=x",
        "Query-only reference changed");
  check(encodeHttpQuery("a b&я") == "a%20b%26%D1%8F", "UTF8 query encoding changed");
  check(normalizeHttpUrl("http://[::1]:80/a") == "http://[::1]/a", "IPv6 normalization changed");
  check(normalizeHttpUrl("https://example.test/книга") == "https://example.test/%D0%BA%D0%BD%D0%B8%D0%B3%D0%B0",
        "Unicode URL path was lost");
  check(resolveHttpUrl("https://example.test/a?old=1", "#new") == "https://example.test/a?old=1",
        "Fragment reference changed its base query");
  check(resolveHttpUrl("https://example.test/a", "//other.test/b") == "https://other.test/b",
        "Network-path reference changed");
  check(resolveHttpUrl("https://example.test/a?old=1", "") == "https://example.test/a?old=1",
        "Empty reference changed its base");

  for (const auto url : {"file:///book", "ftp://example.com/book", "http://user:password@example.com/",
                         "http://@example.com/", "https://example.com/a b", "https://example.com/\n"}) {
    rejects(
      [&] {
        normalizeHttpUrl(url);
      },
      "Unsafe URL was admitted");
  }
}

void transfers() {
  Server server;
  Fixture fixture;
  const auto response = fetchHttp(server.url("/redirect"));

  check(response.body == std::string("A\0B", 3) && response.mediaType == "application/octet-stream" &&
          response.url == server.url("/binary"),
        "Redirect transfer lost final binary body/metadata");
  check(fetchHttp(server.url("/chunked")).body == std::string("A\0B", 3),
        "Chunked transfer/trailer decoding lost binary bytes");
  check(fetchHttp(server.url("/close-body")).body == std::string("A\0B", 3), "HTTP/1.0 EOF-delimited body was lost");
  check(fetchHttp(server.url("/interim")).body == std::string("A\0B", 3),
        "Informational headers hid the final response");
  HttpLimits cumulative;

  cumulative.maxHeaderBytes = 256;
  rejects(
    [&] {
      fetchHttp(server.url("/interim"), cumulative);
    },
    "Informational headers bypassed the cumulative header budget");
  rejects(
    [&] {
      fetchHttp(server.url("/chunked-redirect"), cumulative);
    },
    "Redirect trailers bypassed the cumulative header budget");
  cumulative = {};
  cumulative.maxBytes = 5;
  rejects(
    [&] {
      fetchHttp(server.url("/chunked-redirect"), cumulative);
    },
    "Chunked redirect bodies bypassed the cumulative body budget");
  cumulative = {};
  cumulative.totalTimeoutMs = 200;
  rejects(
    [&] {
      fetchHttp(server.url("/timed-redirect"), cumulative);
    },
    "Redirects restarted the total deadline");

  std::stop_source waitingStop;
  std::jthread cancelWaiting([&] {
    std::this_thread::sleep_for(30ms);
    waitingStop.request_stop();
  });

  rejects(
    [&] {
      fetchHttp(server.url("/delayed"), {}, waitingStop.get_token());
    },
    "Cancellation while waiting for headers was ignored");

  HttpLimits bounded;

  bounded.maxBytes = 2;
  rejects(
    [&] {
      fetchHttp(server.url("/large"), bounded);
    },
    "Oversize HTTP body was admitted");
  bounded.maxBytes = 10000;
  bounded.maxHeaderBytes = 200;
  rejects(
    [&] {
      fetchHttp(server.url("/headers"), bounded);
    },
    "Oversize headers were admitted");
  bounded = {};
  bounded.maxRedirects = 1;
  rejects(
    [&] {
      fetchHttp(server.url("/loop"), bounded);
    },
    "Redirect loop was admitted");

  for (const auto path : {"/credentials", "/file", "/encoding", "/auth", "/restricted", "/partial", "/broken"}) {
    rejects(
      [&] {
        fetchHttp(server.url(path));
      },
      "Unsupported response was admitted");
  }

  bounded = {};
  bounded.totalTimeoutMs = 20;
  rejects(
    [&] {
      fetchHttp(server.url("/delayed"), bounded);
    },
    "Operation timeout was ignored");
  const auto target = fixture.root / "книга.part";
  std::uint64_t reported{};
  const auto downloaded = downloadHttp(server.url("/redirect"), target, {}, {}, [&](std::uint64_t value) {
    reported = value;
  });
  std::ifstream input(target, std::ios::binary);
  const std::string bytes(std::istreambuf_iterator<char>(input), {});

  input.close();
  check(bytes == std::string("A\0B", 3) && reported == 3 && downloaded.bytes == 3,
        "Exclusive download lost bytes or included redirect bodies");
  rejects(
    [&] {
      downloadHttp(server.url("/binary"), target, {});
    },
    "Existing file was overwritten");
  check(std::filesystem::file_size(target) == 3, "Existing file changed after rejection");

  const auto streamed = fixture.root / "streamed.part";
  std::uint64_t last{};
  const auto streaming = downloadHttp(server.url("/stream"), streamed, {}, {}, [&](std::uint64_t value) {
    check(value > last && value <= 128 * 1024, "Streaming progress is not monotonic and bounded");
    last = value;
  });

  check(streaming.bytes == 128 * 1024 && last == streaming.bytes &&
          std::filesystem::file_size(streamed) == streaming.bytes,
        "Streaming download lost bytes or final progress");

  for (const auto path : {"/broken", "/auth", "/loop"}) {
    const auto partial = fixture.root / "failed.part";

    rejects(
      [&] {
        downloadHttp(server.url(path), partial, {});
      },
      "Failed download was admitted");
    check(!std::filesystem::exists(partial), "Failed owned partial survived");
  }

  std::stop_source stop;
  const auto cancelled = fixture.root / "cancelled.part";

  rejects(
    [&] {
      downloadHttp(server.url("/binary"), cancelled, {}, stop.get_token(), [&](std::uint64_t) {
        stop.request_stop();
      });
    },
    "Callback cancellation was ignored");
  check(!std::filesystem::exists(cancelled), "Cancelled partial survived");
  const auto thrown = fixture.root / "thrown.part";
  bool propagated = false;

  try {
    downloadHttp(server.url("/binary"), thrown, {}, {}, [](std::uint64_t) {
      throw std::logic_error("fixture");
    });
  } catch (const std::logic_error &) {
    propagated = true;
  }

  check(propagated && !std::filesystem::exists(thrown), "C callback exception crossed ABI or leaked partial");
  const auto stoppedThrow = fixture.root / "stopped-throw.part";
  std::stop_source stopped;

  propagated = false;

  try {
    downloadHttp(server.url("/binary"), stoppedThrow, {}, stopped.get_token(), [&](std::uint64_t) {
      stopped.request_stop();
      throw std::logic_error("first callback failure");
    });
  } catch (const std::logic_error &) {
    propagated = true;
  }

  check(propagated && !std::filesystem::exists(stoppedThrow),
        "Cancellation replaced the first callback exception or leaked its partial");
}
} // namespace

int main() {
  try {
    urls();
    transfers();
    std::cout << "HTTP URL, bounds, redirect, cancellation and exclusive-file tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
