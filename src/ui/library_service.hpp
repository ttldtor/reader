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
  bool downloadedOnly{};           ///< Scope of the retained page; unchanged while a replacement query is pending.
  std::uint64_t queryGeneration{}; ///< Query whose page is retained.
  bool busy{true};                 ///< Initialization, query or scan in progress.
  bool scanning{};                 ///< A root is being visited.
  bool failed{};                   ///< Terminal worker failure; pending requests cannot complete.
  std::string error;               ///< Worker error; reading remains available. Setup failure requires session restart.
  std::string catalogueIdentity;   ///< Persistent identity of the opened catalogue.
  std::uint64_t resolveGeneration{};       ///< Completed path lookup ticket.
  std::filesystem::path resolvePath;       ///< Exact path requested, even when no publication matches.
  std::optional<LibraryBook> resolvedBook; ///< Owning current-location lookup result.
  std::string resolveError;                ///< Lookup failure, empty for an ordinary missing match.
  std::uint64_t relinkGeneration{};        ///< Completed explicit relink ticket.
  std::filesystem::path relinkOldPath;     ///< Requested prior location.
  std::filesystem::path relinkNewPath;     ///< Requested replacement location.
  std::uint64_t relinkBookId{};            ///< Requested stable publication ID.
  std::string relinkError;                 ///< Relink failure, retained until the next result.
  std::string recoveryNotice;              ///< Startup/mutation recovery information; no book data is deleted.
  std::uint64_t relocateGeneration{};      ///< Completed native relocation ticket.
  std::uint64_t relocateBookId{};          ///< Publication whose existing file was explicitly moved.
  std::filesystem::path relocateOldPath, relocateNewPath; ///< Owning request paths for completion.
  std::string relocateError;    ///< Empty only for a completed filesystem and catalogue operation.
  bool relocateNeedsRecovery{}; ///< A native move may have happened; do not reopen the old path.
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
  /** @brief Request an exact current-path lookup; later pending lookups replace earlier pending ones.
   * @param path Owned file path, at most 4096 native units.
   * @return Monotonic ticket; compare with LibraryState::resolveGeneration before using the result.
   * No database or filesystem access occurs on the caller's thread.
   */
  std::uint64_t requestResolve(std::filesystem::path path);
  /** @brief Request explicit missing-file relink on the worker.
   * @param id Stable publication ID. @param oldPath Previously published path.
   * @param newPath User-selected existing path. @return Monotonic ticket for the retained result.
   * Throws ReaderError for an invalid input or another queued/in-flight relink. File checks and
   * catalogue mutations occur on the worker; errors are published in LibraryState::relinkError.
   */
  std::uint64_t requestRelink(std::uint64_t id, std::filesystem::path oldPath, std::filesystem::path newPath);
  /** @brief Request a journalled same-volume rename/move on the catalogue worker.
   * @param id Stable publication ID. @param oldPath Exact currently recorded existing file.
   * @param newPath Absolute destination filename in an existing folder.
   * @return Monotonic ticket, matched against LibraryState::relocateGeneration.
   * No file I/O runs on the caller. A queued/in-flight association mutation or terminal failure
   * throws ReaderError. An accepted operation completes even when scan cancellation is requested.
   */
  std::uint64_t requestRelocate(std::uint64_t id, std::filesystem::path oldPath, std::filesystem::path newPath);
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

  struct ResolveRequest {
    std::uint64_t generation{};
    std::filesystem::path path;
  };

  struct RelinkRequest {
    std::uint64_t generation{};
    std::uint64_t id{};
    std::filesystem::path oldPath;
    std::filesystem::path newPath;
  };

  std::optional<RelinkRequest> pendingRelocate_;
  std::uint64_t nextRelocate_{};
  bool relocateInFlight_{};
  std::optional<ResolveRequest> pendingResolve_;
  std::optional<RelinkRequest> pendingRelink_;
  std::uint64_t nextResolve_{};
  std::uint64_t nextRelink_{};
  bool relinkInFlight_{};
  std::uint64_t scanEpoch_{};
  std::deque<std::filesystem::path> pendingRoots_;
  bool rescan_{};
  std::stop_source scanStop_;
  std::jthread worker_;
};
} // namespace reader
