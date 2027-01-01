// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/http.hpp"
#include "reader/document.hpp"
#include "http_transport.hpp"
#include <boost/asio/buffer.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/url.hpp>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <limits>
#include <memory>
#include <utility>
#ifdef _WIN32
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace reader {
namespace {
namespace http = boost::beast::http;
namespace urls = boost::urls;
constexpr std::size_t MAX_URL_BYTES = 8192;
constexpr std::size_t MAX_BODY_BYTES = 512 * 1024 * 1024;
constexpr std::size_t MAX_HEADER_BYTES = 1024 * 1024;
constexpr std::size_t BODY_CHUNK_BYTES = 16 * 1024;
constexpr long MAX_TIMEOUT_MS = 300000;
constexpr unsigned MAX_REDIRECTS = 10;
using Clock = http_detail::Clock;

[[noreturn]] void invalid(std::string message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::move(message));
}

[[noreturn]] void ioFailure(std::string message) {
  throw ReaderError(ErrorCode::IO_ERROR, std::move(message));
}

[[noreturn]] void limitFailure(std::string message) {
  throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::move(message));
}

void validateUrlText(std::string_view value) {
  if (value.size() > MAX_URL_BYTES) {
    limitFailure("HTTP URL exceeds the configured byte limit.");
  }

  if (std::ranges::any_of(value, [](unsigned char ch) {
        return ch <= 32 || ch == 127 || ch == '\\';
      })) {
    invalid("HTTP URL contains whitespace, controls or a backslash.");
  }
}

std::string lowerAscii(std::string value) {
  for (auto &ch : value) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }

  return value;
}

std::string encodedUri(std::string_view text) {
  constexpr std::string_view HEX = "0123456789ABCDEF";
  std::string encoded;

  encoded.reserve(text.size());

  for (unsigned char ch : text) {
    if (ch < 128) {
      encoded.push_back(static_cast<char>(ch));
    } else {
      encoded.push_back('%');
      encoded.push_back(HEX[ch >> 4]);
      encoded.push_back(HEX[ch & 15]);
    }
  }

  return encoded;
}

std::string finishUrl(urls::url url) {
  const auto scheme = lowerAscii(std::string(url.scheme()));

  if (scheme != "http" && scheme != "https") {
    invalid("Only HTTP and HTTPS catalogue URLs are supported.");
  }

  if (!url.has_authority() || url.has_userinfo() || url.host().empty()) {
    invalid("HTTP URL requires a host and must not contain credentials.");
  }

  const auto host = url.host();

  if (std::ranges::any_of(host, [](unsigned char ch) {
        return ch <= 32 || ch == 127 || ch == '/' || ch == '\\' || ch == '@';
      })) {
    invalid("HTTP URL host contains an invalid character.");
  }

  if (url.has_port() && !url.port().empty() && url.port_number() == 0) {
    invalid("HTTP URL has an invalid port.");
  }

  url.set_scheme(scheme);
  url.remove_fragment();
  url.normalize();

  if (url.encoded_path().empty()) {
    url.set_path("/");
  }

  if ((scheme == "http" && url.port() == "80") || (scheme == "https" && url.port() == "443") ||
      (url.has_port() && url.port().empty())) {
    url.remove_port();
  }

  auto result = std::string(url.buffer());

  validateUrlText(result);

  return result;
}

http_detail::Endpoint endpointFor(std::string_view value) {
  const auto parsed = urls::parse_uri(value);

  if (!parsed) {
    invalid("Invalid HTTP URL.");
  }

  const auto &url = *parsed;
  http_detail::Endpoint endpoint;

  endpoint.secure = url.scheme() == "https";
  endpoint.host = url.host();

  if (url.host_type() == urls::host_type::ipv6) {
    endpoint.host = url.host_ipv6_address().to_string();
  }

  endpoint.service = url.has_port() ? std::string(url.port()) : endpoint.secure ? "443" : "80";
  endpoint.authority = url.encoded_authority();
  endpoint.target = url.encoded_path();

  if (url.has_query()) {
    endpoint.target += '?';
    endpoint.target += url.encoded_query();
  }

  return endpoint;
}

void validateLimits(const HttpLimits &limits) {
  if (limits.maxBytes == 0 || limits.maxBytes > MAX_BODY_BYTES || limits.maxHeaderBytes == 0 ||
      limits.maxHeaderBytes > MAX_HEADER_BYTES || limits.connectTimeoutMs < 1 ||
      limits.connectTimeoutMs > MAX_TIMEOUT_MS || limits.totalTimeoutMs < 1 || limits.totalTimeoutMs > MAX_TIMEOUT_MS ||
      limits.maxRedirects > MAX_REDIRECTS) {
    invalid("Invalid HTTP body, header, timeout or redirect limit.");
  }
}

// A fresh file is held exclusively on Windows. POSIX callers must retain exclusive ownership
// of the target name during the operation; inode checks avoid deleting a subsequently replaced name.
class OutputFile {
public:
  explicit OutputFile(const std::filesystem::path &path) : path_(std::filesystem::absolute(path)) {
#ifdef _WIN32
    handle_ =
      CreateFileW(path_.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);

    if (handle_ == INVALID_HANDLE_VALUE) {
      ioFailure("Cannot exclusively create the download file.");
    }
#else
    descriptor_ = ::open(path_.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);

    if (descriptor_ < 0) {
      ioFailure("Cannot exclusively create the download file.");
    }
#endif
  }

  OutputFile(const OutputFile &) = delete;
  OutputFile &operator=(const OutputFile &) = delete;

  ~OutputFile() {
#ifdef _WIN32
    if (handle_ != INVALID_HANDLE_VALUE) {
      if (!released_) {
        FILE_DISPOSITION_INFO disposition{TRUE};

        SetFileInformationByHandle(handle_, FileDispositionInfo, &disposition, sizeof(disposition));
      }

      CloseHandle(handle_);
    }
#else
    if (descriptor_ >= 0) {
      if (!released_) {
        struct stat opened{}, named{};

        if (::fstat(descriptor_, &opened) == 0 && ::lstat(path_.c_str(), &named) == 0 &&
            opened.st_dev == named.st_dev && opened.st_ino == named.st_ino) {
          ::unlink(path_.c_str());
        }
      }

      ::close(descriptor_);
    }
#endif
  }

  void write(std::string_view bytes) {
    while (!bytes.empty()) {
#ifdef _WIN32
      const auto count = static_cast<DWORD>(std::min<std::size_t>(bytes.size(), MAXDWORD));
      DWORD written{};

      if (!WriteFile(handle_, bytes.data(), count, &written, nullptr) || written == 0) {
        ioFailure("Could not write the download file.");
      }
#else
      const auto written = ::write(descriptor_, bytes.data(), bytes.size());

      if (written < 0 && errno == EINTR) {
        continue;
      }

      if (written <= 0) {
        ioFailure("Could not write the download file.");
      }
#endif
      bytes.remove_prefix(static_cast<std::size_t>(written));
    }
  }

  void flush() {
#ifdef _WIN32
    if (!FlushFileBuffers(handle_)) {
      ioFailure("Could not flush the download file.");
    }
#else
    if (::fsync(descriptor_) != 0) {
      ioFailure("Could not flush the download file.");
    }
#endif
  }

  void release() noexcept {
    released_ = true;
  }

private:
  std::filesystem::path path_;
  bool released_{};
#ifdef _WIN32
  HANDLE handle_{INVALID_HANDLE_VALUE};
#else
  int descriptor_{-1};
#endif
};


struct Operation {
  Operation(const HttpLimits &bounds, std::stop_token cancellation)
      : limits(bounds), control{Clock::now() + std::chrono::milliseconds(bounds.totalTimeoutMs), cancellation,
                                std::chrono::milliseconds(bounds.connectTimeoutMs)} {
  }

  const HttpLimits &limits;
  http_detail::Control control;
  std::size_t bodyObserved{};
  std::size_t headersObserved{};
  std::uint64_t written{};
  std::string body;
  OutputFile *file{};
  std::function<void(std::uint64_t)> progress;

  void check() const {
    control.check();
  }
};

using Response = http_detail::ResponseHead;

std::string_view trim(std::string_view value) {
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
    value.remove_prefix(1);
  }

  while (!value.empty() &&
         (value.back() == ' ' || value.back() == '\t' || value.back() == '\r' || value.back() == '\n')) {
    value.remove_suffix(1);
  }

  return value;
}

void consumeBody(Operation &operation, const Response &response, std::string_view bytes) {
  operation.check();

  if (bytes.size() > operation.limits.maxBytes - operation.bodyObserved) {
    limitFailure("HTTP response body exceeds the configured byte limit.");
  }

  operation.bodyObserved += bytes.size();

  if (response.status != 200) {
    return;
  }

  if (response.encoded) {
    ioFailure("The server sent unsupported HTTP content encoding; identity was requested.");
  }

  if (operation.file) {
    operation.file->write(bytes);
    operation.written += bytes.size();

    if (operation.progress && !bytes.empty()) {
      // The callback runs synchronously, outside transport callback frames.
      operation.progress(operation.written);
    }
  } else {
    operation.body.append(bytes);
  }
}

// Adapt the owning transport to Beast's synchronous stream requirements.
class BeastStream {
public:
  explicit BeastStream(http_detail::Transport &transport) : transport_(transport) {
  }

  template <class Buffers>
  std::size_t read_some(const Buffers &buffers, boost::system::error_code &error) {
    for (auto it = boost::asio::buffer_sequence_begin(buffers); it != boost::asio::buffer_sequence_end(buffers); ++it) {
      const boost::asio::mutable_buffer buffer(*it);

      if (buffer.size()) {
        const auto count = transport_.readSome({static_cast<char *>(buffer.data()), buffer.size()});

        error = count ? boost::system::error_code{} : boost::asio::error::eof;

        return count;
      }
    }

    error.clear();

    return 0;
  }

  template <class Buffers> std::size_t read_some(const Buffers &buffers) {
    boost::system::error_code error;
    const auto count = read_some(buffers, error);

    if (error) {
      throw boost::system::system_error(error);
    }

    return count;
  }

  template <class Buffers>
  std::size_t write_some(const Buffers &buffers, boost::system::error_code &error) {
    for (auto it = boost::asio::buffer_sequence_begin(buffers); it != boost::asio::buffer_sequence_end(buffers); ++it) {
      const boost::asio::const_buffer buffer(*it);

      if (buffer.size()) {
        error.clear();

        return transport_.writeSome({static_cast<const char *>(buffer.data()), buffer.size()});
      }
    }

    error.clear();

    return 0;
  }

  template <class Buffers> std::size_t write_some(const Buffers &buffers) {
    boost::system::error_code error;
    const auto count = write_some(buffers, error);

    if (error) {
      throw boost::system::system_error(error);
    }

    return count;
  }

private:
  http_detail::Transport &transport_;
};

void parserResult(boost::system::error_code error) {
  if (error == http::error::body_limit || error == http::error::header_limit) {
    limitFailure("HTTP response exceeds the configured body or header limit.");
  }

  if (error) {
    ioFailure("Invalid or incomplete HTTP response: " + error.message());
  }
}

template <class Message> Response responseHead(const Message &message) {
  Response response;

  response.status = message.result_int();

  for (const auto &field : message.base()) {
    const auto value = trim(std::string_view(field.value().data(), field.value().size()));

    if (field.name() == http::field::location) {
      validateUrlText(value);
      response.location = value;
    } else if (field.name() == http::field::content_type) {
      response.mediaType = lowerAscii(std::string(trim(value.substr(0, value.find(';')))));
    } else if (field.name() == http::field::content_encoding) {
      response.encoded |= !value.empty() && lowerAscii(std::string(value)) != "identity";
    }
  }

  return response;
}

Response performBeast(const http_detail::Endpoint &endpoint, Operation &operation) {
  std::unique_ptr<http_detail::Transport> transport;

#ifndef _WIN32
  if (endpoint.secure) {
    transport = http_detail::connectMbedTls(endpoint, operation.control);
  } else
#endif
  {
    transport = http_detail::connectTcp(endpoint, operation.control);
  }

  BeastStream stream(*transport);
  http::request<http::empty_body> request(http::verb::get, endpoint.target, 11);

  request.set(http::field::host, endpoint.authority);
  request.set(http::field::user_agent, "Reader/0.1 OPDS");
  request.set(http::field::accept_encoding, "identity");
  request.keep_alive(false);

  boost::system::error_code error;

  http::write(stream, request, error);
  parserResult(error);

  boost::beast::flat_buffer buffer(operation.limits.maxHeaderBytes + BODY_CHUNK_BYTES);

  for (;;) {
    http::response_parser<http::buffer_body> parser;

    parser.header_limit(static_cast<std::uint32_t>(operation.limits.maxHeaderBytes - operation.headersObserved));
    parser.body_limit(operation.limits.maxBytes - operation.bodyObserved);
    bool trailers{};
    std::size_t trailerPrefix{};

    auto chunkHeader = [&](std::uint64_t size, boost::beast::string_view extensions, boost::system::error_code &) {
      if (size == 0) {
        trailers = true;
        // The extension view points into flat_buffer during the parser callback.
        // Exclude the final chunk marker and its CRLF from actual trailer bytes.
        const auto *begin = static_cast<const char *>(buffer.data().data());

        trailerPrefix = static_cast<std::size_t>(extensions.data() + extensions.size() + 2 - begin);
      }
    };

    parser.on_chunk_header(chunkHeader);

    const auto headerBytes = http::read_header(stream, buffer, parser, error);

    parserResult(error);

    if (headerBytes > operation.limits.maxHeaderBytes - operation.headersObserved) {
      limitFailure("HTTP response headers exceed the configured byte limit.");
    }

    operation.headersObserved += headerBytes;
    auto response = responseHead(parser.get());

    if (response.status >= 100 && response.status < 200 && response.status != 101) {
      continue;
    }

    if (response.status == 200 && response.encoded) {
      ioFailure("The server sent unsupported HTTP content encoding; identity was requested.");
    }

    std::array<char, BODY_CHUNK_BYTES> bytes;

    while (!parser.is_done()) {
      operation.check();
      parser.get().body().data = bytes.data();
      parser.get().body().size = bytes.size();
      const auto readingTrailers = trailers;
      const auto consumed = http::read_some(stream, buffer, parser, error);

      if (trailers) {
        const auto prefix = readingTrailers ? 0 : trailerPrefix;

        if (consumed < prefix || consumed - prefix > operation.limits.maxHeaderBytes - operation.headersObserved) {
          limitFailure("HTTP response trailers exceed the configured header limit.");
        }

        operation.headersObserved += consumed - prefix;
      }

      const auto count = bytes.size() - parser.get().body().size;

      consumeBody(operation, response, {bytes.data(), count});

      if (error == http::error::need_buffer) {
        error.clear();
      }

      parserResult(error);
    }

    return response;
  }
}

#ifdef _WIN32
Response performWindows(const http_detail::Endpoint &endpoint, Operation &operation) {
  auto response = http_detail::requestWindows(
    endpoint, operation.control, operation.limits.maxHeaderBytes - operation.headersObserved);

  if (response.head.headerBytes > operation.limits.maxHeaderBytes - operation.headersObserved) {
    limitFailure("HTTP response headers exceed the configured byte limit.");
  }

  operation.headersObserved += response.head.headerBytes;

  if (response.head.status == 200 && response.head.encoded) {
    ioFailure("The server sent unsupported HTTP content encoding; identity was requested.");
  }

  std::array<char, BODY_CHUNK_BYTES> bytes;

  for (;;) {
    const auto count = response.body->readSome(bytes);

    if (!count) {
      break;
    }

    consumeBody(operation, response.head, {bytes.data(), count});
  }

  return std::move(response.head);
}
#endif

bool redirectStatus(unsigned status) {
  return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

std::pair<std::string, std::string> perform(std::string url, Operation &operation) {
  for (unsigned redirects = 0;; ++redirects) {
    operation.check();
    const auto endpoint = endpointFor(url);
#ifdef _WIN32
    auto response = endpoint.secure ? performWindows(endpoint, operation) : performBeast(endpoint, operation);
#else
    auto response = performBeast(endpoint, operation);
#endif

    operation.check();

    if (response.status == 200) {
      return {std::move(url), std::move(response.mediaType)};
    }

    if (!redirectStatus(response.status)) {
      const auto suffix = response.status == 401 || response.status == 403
                            ? "; authenticated or restricted catalogues are not supported."
                            : ".";

      ioFailure("HTTP status " + std::to_string(response.status) + suffix);
    }

    if (redirects >= operation.limits.maxRedirects) {
      limitFailure("HTTP redirect limit reached.");
    }

    if (response.location.empty()) {
      ioFailure("HTTP redirect has no Location URL.");
    }

    auto next = resolveHttpUrl(url, response.location);

    if (url.starts_with("https:") && !next.starts_with("https:")) {
      ioFailure("HTTPS to HTTP redirects are not allowed.");
    }

    url = std::move(next);
  }
}
} // namespace

std::string normalizeHttpUrl(std::string_view value) {
  validateUrlText(value);
  const auto encoded = encodedUri(value);
  const auto parsed = urls::parse_uri(encoded);

  if (!parsed) {
    invalid("Invalid HTTP URL.");
  }

  return finishUrl(urls::url(*parsed));
}

std::string resolveHttpUrl(std::string_view base, std::string_view reference) {
  validateUrlText(reference);
  const auto normalized = normalizeHttpUrl(base);
  const auto encoded = encodedUri(reference);
  const auto ref = urls::parse_uri_reference(encoded);

  if (!ref) {
    invalid("Invalid relative HTTP URL.");
  }

  urls::url resolved(normalized);

  if (!resolved.resolve(*ref)) {
    invalid("Invalid relative HTTP URL.");
  }

  return finishUrl(std::move(resolved));
}

std::string encodeHttpQuery(std::string_view text) {
  if (text.size() > MAX_URL_BYTES) {
    limitFailure("HTTP query input exceeds the configured byte limit.");
  }

  constexpr std::string_view HEX = "0123456789ABCDEF";
  std::string result;

  result.reserve(text.size() * 3);

  for (const unsigned char ch : text) {
    if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' ||
        ch == '_' || ch == '~') {
      result.push_back(static_cast<char>(ch));
    } else {
      result.push_back('%');
      result.push_back(HEX[ch >> 4]);
      result.push_back(HEX[ch & 15]);
    }
  }

  return result;
}

HttpResponse fetchHttp(std::string_view url, const HttpLimits &limits, std::stop_token stop) {
  validateLimits(limits);
  Operation operation(limits, stop);
  const auto [effective, media] = perform(normalizeHttpUrl(url), operation);

  return {effective, media, std::move(operation.body)};
}

HttpDownload downloadHttp(std::string_view url, const std::filesystem::path &target, const HttpLimits &limits,
                          std::stop_token stop, std::function<void(std::uint64_t)> progress) {
  validateLimits(limits);
  const auto normalized = normalizeHttpUrl(url);
  Operation operation(limits, stop);

  operation.check();
  OutputFile file(target);

  operation.file = &file;
  operation.progress = std::move(progress);
  auto transferred = perform(normalized, operation);
  HttpDownload result{std::move(transferred.first), std::move(transferred.second), operation.written};

  operation.check();
  file.flush();
  operation.check();
  file.release();

  return result;
}
} // namespace reader
