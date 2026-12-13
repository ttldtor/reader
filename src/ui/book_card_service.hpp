// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <condition_variable>
#include <functional>
#include <mutex>
#include <reader/book_details.hpp>
#include <reader/http.hpp>
#include <reader/library.hpp>
#include <reader/opds.hpp>
#include <thread>

namespace reader {
/** @brief Owning on-demand details, independent of the reading document and catalogue rows. */
struct BookCardState {
  std::uint64_t generation{};       ///< Exact request identity; older completions are never substituted.
  BookDetails details;              ///< Metadata, description and optional bounded encoded cover.
  std::vector<std::string> formats; ///< Advertised direct formats or the local publication's format.
  std::filesystem::path local;      ///< Local path, empty for an unacquired remote entry.
  std::string notice;               ///< Nonfatal detail/cover diagnostic; metadata remains readable.
  bool busy{};                      ///< A worker is retrieving optional details.
};

/** @brief Lazy, single-worker details reader. No database or terminal work is performed.
 * Observers run under the service mutex and must be prompt, nonreentrant and worker-safe.
 * Destruction cancels and joins its worker; filesystem/DNS cancellation remains cooperative.
 */
class BookCardService {
public:
  /** @param details Finite local description/cover/read bounds.
   * @param http Finite remote cover transport limits; body size also respects maxCoverBytes.
   */
  explicit BookCardService(BookDetailsLimits details = {}, HttpLimits http = {.maxBytes = 4 * 1024 * 1024});
  ~BookCardService(); ///< Cancel and join only the owned worker.
  /** @param callback Owning snapshot observer, or empty to disconnect. Never capture UI nodes. */
  void observe(std::function<void(std::shared_ptr<const BookCardState>)> callback);
  /** @param book Owning catalogue record; paths are read only after this explicit request.
   * @param cover Whether to read optional embedded cover bytes.
   * @return Positive request generation. Starts the worker lazily and supersedes older requests.
   */
  std::uint64_t local(LibraryBook book, bool cover = true);
  /** @param entry Owning immutable publication entry; no ebook acquisition is performed.
   * @param cover Whether an advertised cover may be fetched; false performs no HTTP request.
   * @return Positive request generation. Only its advertised cover may be fetched.
   */
  std::uint64_t remote(OpdsEntry entry, bool cover = true);
  /** @brief Cancel queued/active details. Existing immutable snapshots remain valid. */
  void cancel();

private:
  struct Request {
    std::uint64_t generation{};
    std::optional<LibraryBook> local;
    std::optional<OpdsEntry> remote;
    std::shared_ptr<BookCardState> failure;
    std::stop_source cancellation;
    bool cover{true};
  };

  std::uint64_t submit(Request request);
  void publish(std::shared_ptr<const BookCardState> state);
  void run(std::stop_token stop) noexcept;
  BookDetailsLimits limits_;
  HttpLimits http_;
  std::mutex mutex_;
  std::condition_variable_any wake_;
  std::function<void(std::shared_ptr<const BookCardState>)> observer_;
  std::shared_ptr<const BookCardState> empty_{std::make_shared<BookCardState>()};
  std::shared_ptr<const BookCardState> state_{empty_};
  std::shared_ptr<Request> pending_;
  std::uint64_t generation_{};
  std::stop_source active_;
  bool workerExited_{};
  std::jthread worker_;
};
} // namespace reader
