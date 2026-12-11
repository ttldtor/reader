// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif

#include "reader/http.hpp"
#include "reader/document.hpp"
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <curl/curl.h>
#include <exception>
#include <limits>
#include <memory>
#include <utility>
#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <sys/stat.h>
#  include <unistd.h>
#endif

namespace reader {
namespace {
constexpr std::size_t MAX_URL_BYTES = 8192;
constexpr std::size_t MAX_BODY_BYTES = 512 * 1024 * 1024;
constexpr std::size_t MAX_HEADER_BYTES = 1024 * 1024;
constexpr long MAX_TIMEOUT_MS = 300000;
constexpr unsigned MAX_REDIRECTS = 10;
using Clock = std::chrono::steady_clock;

[[noreturn]] void invalid(std::string message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::move(message));
}

[[noreturn]] void ioFailure(std::string message) {
  throw ReaderError(ErrorCode::IO_ERROR, std::move(message));
}

[[noreturn]] void limitFailure(std::string message) {
  throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::move(message));
}

struct CurlLibrary {
  CurlLibrary() {
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
      ioFailure("Could not initialize the HTTP client.");
    }
  }

  ~CurlLibrary() {
    curl_global_cleanup();
  }
};

void initializeCurl() {
  static CurlLibrary library;
}

struct UrlDelete {
  void operator()(CURLU *url) const noexcept {
    curl_url_cleanup(url);
  }
};

using Url = std::unique_ptr<CURLU, UrlDelete>;

struct CurlDelete {
  void operator()(CURL *curl) const noexcept {
    curl_easy_cleanup(curl);
  }
};

using Easy = std::unique_ptr<CURL, CurlDelete>;

struct CurlStringDelete {
  void operator()(char *value) const noexcept {
    curl_free(value);
  }
};

using CurlString = std::unique_ptr<char, CurlStringDelete>;

void validateUrlText(std::string_view value) {
  if (value.size() > MAX_URL_BYTES) {
    limitFailure("HTTP URL exceeds the configured byte limit.");
  }

  if (std::ranges::any_of(value, [](unsigned char ch) {
        return ch <= 32 || ch == 127;
      })) {
    invalid("HTTP URL contains whitespace or control characters.");
  }
}

std::string part(CURLU *url, CURLUPart which, unsigned flags = 0) {
  char *value{};
  const auto code = curl_url_get(url, which, &value, flags);
  CurlString owned(value);

  if (code != CURLUE_OK) {
    return {};
  }

  return value;
}

std::string lowerAscii(std::string value) {
  for (auto &ch : value) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }

  return value;
}

std::string finishUrl(CURLU *url) {
  const auto scheme = lowerAscii(part(url, CURLUPART_SCHEME));

  if (scheme != "http" && scheme != "https") {
    invalid("Only HTTP and HTTPS catalogue URLs are supported.");
  }

  for (const auto which : {CURLUPART_USER, CURLUPART_PASSWORD, CURLUPART_OPTIONS}) {
    char *value{};
    const auto code = curl_url_get(url, which, &value, 0);
    CurlString owned(value);

    if (code == CURLUE_OK) {
      invalid("Credentials in catalogue URLs are not supported.");
    }
  }

  const auto host = lowerAscii(part(url, CURLUPART_HOST));

  if (host.empty()) {
    invalid("HTTP URL has no host.");
  }

  if (curl_url_set(url, CURLUPART_SCHEME, scheme.c_str(), 0) != CURLUE_OK ||
      curl_url_set(url, CURLUPART_HOST, host.c_str(), 0) != CURLUE_OK ||
      curl_url_set(url, CURLUPART_FRAGMENT, nullptr, 0) != CURLUE_OK) {
    invalid("Could not normalize the HTTP URL.");
  }

  auto result = part(url, CURLUPART_URL, CURLU_NO_DEFAULT_PORT);

  if (result.empty()) {
    invalid("Invalid HTTP URL.");
  }

  validateUrlText(result);

  return result;
}

Url makeUrl() {
  initializeCurl();
  Url result(curl_url());

  if (!result) {
    throw std::bad_alloc();
  }

  return result;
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
      : limits(bounds), stop(cancellation), deadline(Clock::now() + std::chrono::milliseconds(bounds.totalTimeoutMs)) {
  }

  const HttpLimits &limits;
  std::stop_token stop;
  Clock::time_point deadline;
  std::size_t bodyObserved{};
  std::size_t headersObserved{};
  std::uint64_t written{};
  std::exception_ptr failure;
  std::string body;
  OutputFile *file{};
  std::function<void(std::uint64_t)> progress;

  void check() const {
    if (stop.stop_requested()) {
      ioFailure("HTTP request cancelled.");
    }

    if (Clock::now() >= deadline) {
      ioFailure("HTTP operation timed out.");
    }
  }
};

struct Response {
  explicit Response(Operation &state) : operation(state) {
  }

  Operation &operation;
  long status{};
  std::string location;
  std::string mediaType;
  bool encoded{};
};

std::size_t callbackBytes(std::size_t size, std::size_t count) {
  if (size != 0 && count > std::numeric_limits<std::size_t>::max() / size) {
    limitFailure("HTTP callback size overflow.");
  }

  return size * count;
}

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

std::size_t headerCallback(char *bytes, std::size_t size, std::size_t count, void *context) noexcept {
  auto &response = *static_cast<Response *>(context);
  auto &operation = response.operation;

  try {
    operation.check();
    const auto length = callbackBytes(size, count);

    if (length > operation.limits.maxHeaderBytes - operation.headersObserved) {
      limitFailure("HTTP response headers exceed the configured byte limit.");
    }

    operation.headersObserved += length;
    const std::string_view line(bytes, length);

    if (line.starts_with("HTTP/")) {
      const auto separator = line.find(' ');

      if (separator == std::string_view::npos || separator + 3 >= line.size()) {
        ioFailure("Invalid HTTP response status.");
      }

      const auto digits = line.substr(separator + 1, 3);

      if (!std::ranges::all_of(digits, [](char ch) {
            return ch >= '0' && ch <= '9';
          })) {
        ioFailure("Invalid HTTP response status.");
      }

      response.status = (digits[0] - '0') * 100 + (digits[1] - '0') * 10 + digits[2] - '0';
      response.location.clear();
      response.mediaType.clear();
      response.encoded = false;
    } else if (const auto colon = line.find(':'); colon != std::string_view::npos) {
      const auto name = lowerAscii(std::string(line.substr(0, colon)));
      const auto value = trim(line.substr(colon + 1));

      if (name == "location") {
        if (value.size() > MAX_URL_BYTES) {
          limitFailure("HTTP redirect URL exceeds the configured byte limit.");
        }

        response.location = value;
      } else if (name == "content-type") {
        response.mediaType = lowerAscii(std::string(trim(value.substr(0, value.find(';')))));
      } else if (name == "content-encoding") {
        response.encoded = !value.empty() && lowerAscii(std::string(value)) != "identity";
      }
    }

    return length;
  } catch (...) {
    if (!operation.failure) {
      operation.failure = std::current_exception();
    }

    return 0;
  }
}

std::size_t bodyCallback(char *bytes, std::size_t size, std::size_t count, void *context) noexcept {
  auto &response = *static_cast<Response *>(context);
  auto &operation = response.operation;

  try {
    operation.check();
    const auto length = callbackBytes(size, count);

    if (length > operation.limits.maxBytes - operation.bodyObserved) {
      limitFailure("HTTP response body exceeds the configured byte limit.");
    }

    operation.bodyObserved += length;

    // Discard bounded redirect/error bodies. Only an HTTP200 body reaches the caller/file.
    if (response.status == 200) {
      if (response.encoded) {
        ioFailure("The server sent unsupported HTTP content encoding; identity was requested.");
      }

      if (operation.file) {
        operation.file->write({bytes, length});
        operation.written += length;

        if (operation.progress) {
          operation.progress(operation.written);
        }
      } else {
        operation.body.append(bytes, length);
      }
    }

    return length;
  } catch (...) {
    if (!operation.failure) {
      operation.failure = std::current_exception();
    }

    return 0;
  }
}

int progressCallback(void *context, curl_off_t, curl_off_t, curl_off_t, curl_off_t) noexcept {
  auto &operation = *static_cast<Operation *>(context);

  try {
    operation.check();

    return 0;
  } catch (...) {
    if (!operation.failure) {
      operation.failure = std::current_exception();
    }

    return 1;
  }
}

template <class Value> void option(CURL *curl, CURLoption which, Value value) {
  if (curl_easy_setopt(curl, which, value) != CURLE_OK) {
    ioFailure("Could not configure the HTTP client.");
  }
}

bool redirectStatus(long status) {
  return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

std::pair<std::string, std::string> perform(std::string url, Operation &operation) {
  initializeCurl();

  for (unsigned redirects = 0;; ++redirects) {
    operation.check();
    // Callback storage must outlive the easy handle, including connection cleanup.
    Response response(operation);
    Easy curl(curl_easy_init());

    if (!curl) {
      throw std::bad_alloc();
    }

    const auto remaining = std::max<long>(
      1, static_cast<long>(
           std::chrono::duration_cast<std::chrono::milliseconds>(operation.deadline - Clock::now()).count()));

    option(curl.get(), CURLOPT_URL, url.c_str());
    option(curl.get(), CURLOPT_PROTOCOLS_STR, "http,https");
    option(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
    option(curl.get(), CURLOPT_NOSIGNAL, 1L);
    option(curl.get(), CURLOPT_HTTP09_ALLOWED, 0L);
    option(curl.get(), CURLOPT_MAXFILESIZE_LARGE, static_cast<curl_off_t>(operation.limits.maxBytes));
    option(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, std::min(operation.limits.connectTimeoutMs, remaining));
    option(curl.get(), CURLOPT_TIMEOUT_MS, remaining);
    option(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
    option(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
    option(curl.get(), CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));
    option(curl.get(), CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
    option(curl.get(), CURLOPT_USERAGENT, "Reader/0.1 OPDS");
    option(curl.get(), CURLOPT_ACCEPT_ENCODING, "identity");
    option(curl.get(), CURLOPT_HTTP_CONTENT_DECODING, 0L);
    option(curl.get(), CURLOPT_HEADERFUNCTION, &headerCallback);
    option(curl.get(), CURLOPT_HEADERDATA, &response);
    option(curl.get(), CURLOPT_WRITEFUNCTION, &bodyCallback);
    option(curl.get(), CURLOPT_WRITEDATA, &response);
    option(curl.get(), CURLOPT_XFERINFOFUNCTION, &progressCallback);
    option(curl.get(), CURLOPT_XFERINFODATA, &operation);
    option(curl.get(), CURLOPT_NOPROGRESS, 0L);
    const auto code = curl_easy_perform(curl.get());

    if (operation.failure) {
      std::rethrow_exception(operation.failure);
    }

    operation.check();

    if (code != CURLE_OK) {
      ioFailure(std::string("HTTP transfer failed: ") + curl_easy_strerror(code));
    }

    if (response.status == 200) {
      if (response.encoded) {
        ioFailure("The server sent unsupported HTTP content encoding; identity was requested.");
      }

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

std::string normalizeHttpUrl(std::string_view url) {
  validateUrlText(url);
  auto parsed = makeUrl();
  const std::string owned(url);

  if (curl_url_set(parsed.get(), CURLUPART_URL, owned.c_str(), 0) != CURLUE_OK) {
    invalid("Invalid HTTP URL.");
  }

  return finishUrl(parsed.get());
}

std::string resolveHttpUrl(std::string_view base, std::string_view reference) {
  validateUrlText(reference);
  auto parsed = makeUrl();
  const auto normalized = normalizeHttpUrl(base);
  const std::string owned(reference);

  if (curl_url_set(parsed.get(), CURLUPART_URL, normalized.c_str(), 0) != CURLUE_OK ||
      (!reference.empty() && curl_url_set(parsed.get(), CURLUPART_URL, owned.c_str(), 0) != CURLUE_OK)) {
    invalid("Invalid relative HTTP URL.");
  }

  return finishUrl(parsed.get());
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
