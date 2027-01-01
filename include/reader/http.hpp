// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

/** @file
 * @brief Bounded native HTTP(S), URI resolution and exclusive streaming downloads.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

namespace reader {
/** @brief Finite HTTP response and time budgets, independent from parsed catalogue limits. */
struct HttpLimits {
  std::size_t maxBytes{2 * 1024 * 1024}; ///< Maximum body bytes across all redirect responses; 1..512 MiB.
  std::size_t maxHeaderBytes{64 * 1024}; ///< Maximum header bytes across all responses; 1..1 MiB.
  long connectTimeoutMs{10000};          ///< Connection timeout in milliseconds; 1..300000.
  long totalTimeoutMs{60000};            ///< Total operation timeout in milliseconds; 1..300000.
  unsigned maxRedirects{5};              ///< Maximum redirects, 0..10; HTTPS never downgrades to HTTP.
};

/** @brief Owning bounded body from one successful HTTP 200 response. */
struct HttpResponse {
  std::string url;       ///< Effective normalized HTTP/S URL, with no userinfo or fragment.
  std::string mediaType; ///< Content-Type without parameters, normalized to lowercase ASCII.
  std::string body;      ///< Response bytes, which may contain binary data.
};

/** @brief Completed exclusive-create download; ownership of target passes to the caller on return. */
struct HttpDownload {
  std::string url;       ///< Effective normalized HTTP/S URL, with no userinfo or fragment.
  std::string mediaType; ///< Content-Type without parameters, normalized to lowercase ASCII.
  std::uint64_t bytes{}; ///< Body bytes written to the target.
};

/** @param url Absolute HTTP/S URL, at most 8192 UTF-8 bytes.
 * @return Owning normalized URL with fragment removed. Rejects credentials, controls and other schemes.
 * Throws ReaderError for invalid input or bad_alloc on allocation failure. No I/O is performed.
 */
std::string normalizeHttpUrl(std::string_view url);
/** @param base Absolute HTTP/S base URL. @param reference Relative or absolute URI reference.
 * @return Resolved normalized HTTP/S URL, with the same admission policy as normalizeHttpUrl.
 * No network or filesystem I/O is performed.
 */
std::string resolveHttpUrl(std::string_view base, std::string_view reference);
/** @param text UTF-8 search input bytes, at most 8192. @return RFC3986 percent-encoded query component.
 * ASCII unreserved bytes remain literal; other bytes are encoded individually. No I/O is performed.
 */
std::string encodeHttpQuery(std::string_view text);
/** @param url Explicit HTTP/S URL. @param limits Body/header/time/redirect admission bounds.
 * @param stop Cooperative cancellation; DNS/platform calls may delay observation.
 * @return Owning bounded response from HTTP 200; other status codes throw ReaderError(IO_ERROR).
 * TLS peer and hostname verification are mandatory. Cookies, netrc and ambient proxy credentials are not used.
 * Only HTTP/S is enabled; redirects are bounded and HTTPS cannot downgrade to HTTP.
 * The operation owns its transport and callback storage until all asynchronous completions return.
 * Progress callbacks execute on the calling thread and exceptions propagate there. No UI, state or book files are
 * touched.
 */
HttpResponse fetchHttp(std::string_view url, const HttpLimits &limits = {}, std::stop_token stop = {});
/** @param url Explicit HTTP/S URL. @param target New caller-selected file; its parent must exist and its name must
 * remain exclusively owned by the caller throughout the operation (no concurrent rename/replacement).
 * @param limits Body/header/time/redirect admission bounds. @param stop Cooperative cancellation.
 * @param progress Optional synchronous body-byte callback, on the calling thread; may throw, must not reenter.
 * @return Completed download metadata; caller owns the target after return.
 * Exclusive creation never overwrites an existing file. Any failure/cancellation removes only the owned
 * newly created partial target. Progress excludes discarded redirect bodies. TLS and callback guarantees
 * match fetchHttp. A disk/HTTP/cancellation failure throws ReaderError; callback exceptions propagate.
 */
HttpDownload downloadHttp(std::string_view url, const std::filesystem::path &target, const HttpLimits &limits,
                          std::stop_token stop = {}, std::function<void(std::uint64_t)> progress = {});
} // namespace reader
