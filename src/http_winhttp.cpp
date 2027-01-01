// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "http_transport.hpp"
#include "reader/document.hpp"
#include <boost/asio/buffer.hpp>
#include <boost/beast/http.hpp>
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <array>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <utility>
#include <vector>

namespace reader::http_detail {
namespace {
namespace http = boost::beast::http;
constexpr auto CANCELLATION_POLL = std::chrono::milliseconds(25);

[[noreturn]] void windowsFailure(DWORD code) {
  const auto kind = code == ERROR_WINHTTP_HEADER_SIZE_OVERFLOW ? ErrorCode::LIMIT_EXCEEDED : ErrorCode::IO_ERROR;

  throw ReaderError(kind, "Windows HTTPS request failed (error " + std::to_string(code) + ").");
}

std::wstring wide(std::string_view text) {
  const auto size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0);

  if (!size) {
    windowsFailure(ERROR_INVALID_PARAMETER);
  }

  std::wstring result(size, L'\0');

  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), size)) {
    windowsFailure(GetLastError());
  }

  return result;
}

std::string utf8(std::wstring_view text) {
  const auto size =
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);

  if (!size) {
    windowsFailure(ERROR_INVALID_DATA);
  }

  std::string result(size, '\0');

  if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), result.data(), size,
                           nullptr, nullptr)) {
    windowsFailure(GetLastError());
  }

  return result;
}

std::string_view trimOws(std::string_view value) {
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
    value.remove_prefix(1);
  }

  while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
    value.remove_suffix(1);
  }

  return value;
}

std::string lower(std::string value) {
  for (auto &ch : value) {
    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }
  }

  return value;
}

class Handle {
public:
  ~Handle() {
    if (handle_) {
      WinHttpCloseHandle(handle_);
    }
  }

  void reset(HINTERNET handle) {
    if (!handle) {
      windowsFailure(GetLastError());
    }

    handle_ = handle;
  }

  HINTERNET get() const noexcept {
    return handle_;
  }

private:
  HINTERNET handle_{};
};

struct Completion {
  std::mutex mutex;
  std::condition_variable changed;
  DWORD expected{};
  DWORD error{};
  DWORD bytes{};
  bool done{};
  bool closed{};
  std::array<char, 16 * 1024> readBuffer{};

  static void CALLBACK notify(HINTERNET, DWORD_PTR context, DWORD status, void *information, DWORD length) noexcept {
    if (!context) {
      return;
    }

    auto &state = *reinterpret_cast<Completion *>(context);
    const std::lock_guard lock(state.mutex);

    if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
      state.closed = true;
    } else if (status == WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) {
      state.error = information && length >= sizeof(WINHTTP_ASYNC_RESULT)
                      ? static_cast<WINHTTP_ASYNC_RESULT *>(information)->dwError
                      : ERROR_WINHTTP_INTERNAL_ERROR;
      state.done = true;
    } else if (status == state.expected) {
      state.bytes = status == WINHTTP_CALLBACK_STATUS_READ_COMPLETE ? length : 0;
      state.done = true;
    }

    state.changed.notify_all();
  }
};

// Production HTTPS uses WinHTTP. Internal loopback tests also exercise its plaintext reader.
// All application callbacks and file writes remain on the caller thread.
// The final HANDLE_CLOSING callback is drained before the C callback context can be released.
class WindowsBody final : public Transport {
public:
  explicit WindowsBody(const Control &control) : control_(control), completion_(std::make_unique<Completion>()) {
  }

  ~WindowsBody() override {
    closeRequest();
  }

  ResponseHead initialize(const Endpoint &endpoint, std::size_t maxHeaderBytes) {
    control_.check();
    const auto connectionDeadline = control_.connectionDeadline();

    session_.reset(WinHttpOpen(L"Reader/0.1 OPDS", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));

    DWORD protocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    protocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    option(session_.get(), WINHTTP_OPTION_SECURE_PROTOCOLS, protocols);

    const auto remaining = std::max<long long>(
      1, std::chrono::duration_cast<std::chrono::milliseconds>(control_.deadline - Clock::now()).count());
    const auto connection = static_cast<int>(std::min<long long>(remaining, control_.connectTimeout.count()));

    if (!WinHttpSetTimeouts(session_.get(), connection, connection, static_cast<int>(remaining), static_cast<int>(remaining))) {
      windowsFailure(GetLastError());
    }

    const auto host = wide(endpoint.host);
    connection_.reset(WinHttpConnect(session_.get(), host.c_str(),
                                    static_cast<INTERNET_PORT>(std::stoul(endpoint.service)), 0));
    const auto target = wide(endpoint.target);

    request_ = WinHttpOpenRequest(connection_.get(), L"GET", target.c_str(), L"HTTP/1.1", WINHTTP_NO_REFERER,
                                  WINHTTP_DEFAULT_ACCEPT_TYPES,
                                  (endpoint.secure ? WINHTTP_FLAG_SECURE : 0) |
                                    WINHTTP_FLAG_ESCAPE_DISABLE | WINHTTP_FLAG_ESCAPE_DISABLE_QUERY);

    if (!request_) {
      windowsFailure(GetLastError());
    }

    option(request_, WINHTTP_OPTION_DISABLE_FEATURE,
           DWORD{WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS |
                 WINHTTP_DISABLE_KEEP_ALIVE});
    option(request_, WINHTTP_OPTION_AUTOLOGON_POLICY, DWORD{WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH});
    option(request_, WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL, DWORD{0});
    option(request_, WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, static_cast<DWORD>(maxHeaderBytes));

    // Do not supply an automatically selected client certificate.
    if (endpoint.secure &&
        !WinHttpSetOption(request_, WINHTTP_OPTION_CLIENT_CERT_CONTEXT, WINHTTP_NO_CLIENT_CERT_CONTEXT, 0)) {
      windowsFailure(GetLastError());
    }

    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(completion_.get());

    if (!WinHttpSetOption(request_, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) {
      windowsFailure(GetLastError());
    }

    if (WinHttpSetStatusCallback(request_, &Completion::notify,
                                 WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES,
                                 0) == WINHTTP_INVALID_STATUS_CALLBACK) {
      windowsFailure(GetLastError());
    }

    callbackInstalled_ = true;
    prepare(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE);

    if (!WinHttpSendRequest(request_, L"Accept-Encoding: identity\r\n", static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0,
                            0, context) && GetLastError() != ERROR_IO_PENDING) {
      windowsFailure(GetLastError());
    }

    wait(connectionDeadline);
    prepare(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE);

    if (!WinHttpReceiveResponse(request_, nullptr) && GetLastError() != ERROR_IO_PENDING) {
      windowsFailure(GetLastError());
    }

    wait(control_.deadline);

    return headers(maxHeaderBytes);
  }

  std::size_t readSome(std::span<char> bytes) override {
    if (bytes.empty()) {
      return 0;
    }

    try {
      prepare(WINHTTP_CALLBACK_STATUS_READ_COMPLETE);
      const auto capacity = std::min(bytes.size(), completion_->readBuffer.size());

      // WinHTTP never receives the caller's borrowed span. Completion owns all async IO storage.
      if (!WinHttpReadData(request_, completion_->readBuffer.data(), static_cast<DWORD>(capacity), nullptr) &&
          GetLastError() != ERROR_IO_PENDING) {
        windowsFailure(GetLastError());
      }

      const auto count = wait(control_.deadline);

      if (count > capacity) {
        windowsFailure(ERROR_WINHTTP_INVALID_SERVER_RESPONSE);
      }

      std::copy_n(completion_->readBuffer.data(), count, bytes.data());

      return count;
    } catch (...) {
      // Synchronous stream operations cannot return while a platform read still owns their storage.
      closeRequest();

      throw;
    }
  }

  std::size_t writeSome(std::span<const char>) override {
    throw ReaderError(ErrorCode::IO_ERROR, "The Windows HTTPS body stream is read-only.");
  }

private:
  void closeRequest() noexcept {
    if (!request_) {
      return;
    }

    const auto request = std::exchange(request_, nullptr);
    const auto closed = WinHttpCloseHandle(request);

    if (callbackInstalled_ && closed) {
      std::unique_lock lock(completion_->mutex);

      completion_->changed.wait(lock, [&] {
        return completion_->closed;
      });
    } else if (callbackInstalled_ && !closed) {
      // Preserve both registered callback state and its async read buffer on an unexpected close failure.
      static_cast<void>(completion_.release());
    }
  }

  static void option(HINTERNET handle, DWORD name, DWORD value) {
    if (!WinHttpSetOption(handle, name, &value, sizeof(value))) {
      windowsFailure(GetLastError());
    }
  }

  void prepare(DWORD expected) {
    control_.check();

    if (!request_ || !completion_) {
      windowsFailure(ERROR_INVALID_HANDLE);
    }

    const std::lock_guard lock(completion_->mutex);

    completion_->expected = expected;
    completion_->done = false;
    completion_->bytes = 0;
    completion_->error = 0;
  }

  DWORD wait(Clock::time_point deadline) {
    std::unique_lock lock(completion_->mutex);

    while (!completion_->done) {
      control_.check();

      if (Clock::now() >= deadline) {
        throw ReaderError(ErrorCode::IO_ERROR, "Windows HTTPS operation timed out.");
      }

      completion_->changed.wait_until(lock, std::min(deadline, Clock::now() + CANCELLATION_POLL));
    }

    const auto error = completion_->error;
    const auto bytes = completion_->bytes;

    lock.unlock();
    control_.check();

    if (Clock::now() >= deadline) {
      throw ReaderError(ErrorCode::IO_ERROR, "Windows HTTPS operation timed out.");
    }

    if (error) {
      windowsFailure(error);
    }

    return bytes;
  }

  ResponseHead headers(std::size_t maxHeaderBytes) {
    DWORD size{};

    if (WinHttpQueryHeaders(request_, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, nullptr, &size,
                            WINHTTP_NO_HEADER_INDEX) || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
      windowsFailure(ERROR_WINHTTP_INVALID_SERVER_RESPONSE);
    }

    if (size > (maxHeaderBytes + 1) * sizeof(wchar_t)) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Windows HTTPS response headers exceed the configured limit.");
    }

    std::vector<wchar_t> text(size / sizeof(wchar_t) + 1);

    if (!WinHttpQueryHeaders(request_, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX, text.data(), &size,
                             WINHTTP_NO_HEADER_INDEX)) {
      windowsFailure(GetLastError());
    }

    const auto end = std::find(text.begin(), text.end(), L'\0');
    auto raw = utf8({text.data(), static_cast<std::size_t>(end - text.begin())});

    if (!raw.ends_with("\r\n\r\n")) {
      raw += "\r\n";
    }

    if (raw.size() > maxHeaderBytes) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Windows HTTPS response headers exceed the configured limit.");
    }

    http::response_parser<http::empty_body> parser;

    parser.header_limit(static_cast<std::uint32_t>(maxHeaderBytes));
    parser.skip(true);

    boost::system::error_code error;

    parser.put(boost::asio::buffer(raw), error);

    if (error || !parser.is_header_done()) {
      windowsFailure(ERROR_WINHTTP_INVALID_SERVER_RESPONSE);
    }

    ResponseHead result;

    result.status = parser.get().result_int();
    result.headerBytes = raw.size();

    for (const auto &field : parser.get().base()) {
      const std::string value(field.value());

      if (field.name() == http::field::location) {
        result.location = value;
      } else if (field.name() == http::field::content_type) {
        result.mediaType = lower(std::string(trimOws(std::string_view(value).substr(0, value.find(';')))));
      } else if (field.name() == http::field::content_encoding) {
        result.encoded |= !value.empty() && lower(value) != "identity";
      }
    }

    return result;
  }

  const Control &control_;
  Handle session_;
  Handle connection_;
  HINTERNET request_{};
  std::unique_ptr<Completion> completion_;
  bool callbackInstalled_{};
};
} // namespace

WindowsResponse requestWindows(const Endpoint &endpoint, const Control &control, std::size_t maxHeaderBytes) {
  auto body = std::make_unique<WindowsBody>(control);
  auto head = body->initialize(endpoint, maxHeaderBytes);

  return {std::move(head), std::move(body)};
}
} // namespace reader::http_detail
