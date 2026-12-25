// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <condition_variable>
#include <deque>
#include <mutex>
#include <reader/library.hpp>
#include <thread>

namespace reader {
/** @brief Worker-owned catalogue result; published pages never alias mutable storage. */
struct LibraryState {
  std::shared_ptr<const LibraryPage> page{std::make_shared<LibraryPage>()}; ///< Bounded query result.
  std::vector<LibraryRoot> roots;                                           ///< Explicitly registered directories.
  LibraryScanProgress progress;                                             ///< Latest durable scan progress.
  bool downloadedOnly{}; ///< Scope of the retained page; unchanged while a replacement query is pending.
  std::uint64_t queryGeneration{};                                          ///< Query whose page is retained.
  bool busy{true};   ///< Initialization, query or scan in progress.
  bool scanning{};   ///< A root is being visited.
  std::string error; ///< Worker error; reading remains available. Setup failure requires session restart.
};

/** @brief Lazy, single-worker catalogue; never performs database/book I/O on UI.
 * Owns and joins its worker. Observers must retain only worker-safe values (for
 * example a Scheduler Publisher), never UI nodes or a borrowed application.
 */
class LibraryService {
public:
  /** @param database Owning database path, or :memory: for a no-state session.
   * @param limits Finite catalogue/scanner limits, validated on the worker.
   */
  explicit LibraryService(std::filesystem::path database, LibraryLimits limits = {});
  ~LibraryService(); ///< Cancel and join only this service's worker.
  LibraryService(const LibraryService &) = delete;
  LibraryService &operator=(const LibraryService &) = delete;

  /** @brief Start once; construction itself neither reads nor creates files. */
  void start();
  /** @param callback Prompt, non-reentrant worker-safe notification; empty disconnects it.
   * Called under the service mutex to order initial state and updates. Must not
   * call this service or access UI; a Scheduler Publisher is suitable. Exceptions are ignored.
   * The current immutable state is sent immediately, possibly on the caller's thread.
   */
  void observe(std::function<void(std::shared_ptr<const LibraryState>)> callback);
  /** @return Current owning immutable state, without database access. */
  std::shared_ptr<const LibraryState> snapshot() const;
  /** @param query Owning bounded desired query; last pending query replaces earlier ones.
   * @return Monotonic generation for stale-page admission on UI.
   */
  std::uint64_t requestQuery(LibraryQuery query);
  /** @param root Explicit directory to scan; validation and all traversal run on the worker. */
  void addRoot(std::filesystem::path root);
  /** @brief Request scans of saved roots, without inventing default directories. */
  void rescan();
  /** @brief Cancel the active scan and discard queued scans; query requests survive. */
  void cancel();

private:
  void run(std::stop_token stop) noexcept;
  void publish(std::shared_ptr<const LibraryState> state);
  std::filesystem::path database_;
  LibraryLimits limits_;
  mutable std::mutex mutex_;
  std::condition_variable_any wake_;
  std::function<void(std::shared_ptr<const LibraryState>)> observer_;
  std::shared_ptr<const LibraryState> state_, emergency_;
  LibraryQuery query_;
  std::uint64_t queryGeneration_{};
  std::uint64_t scanEpoch_{};
  std::deque<std::filesystem::path> pendingRoots_;
  bool rescan_{};
  std::stop_source scanStop_;
  std::jthread worker_;
};
} // namespace reader
