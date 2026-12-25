// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <condition_variable>
#include <mutex>
#include <reader/http.hpp>
#include <reader/library.hpp>
#include <reader/opds.hpp>
#include <thread>

namespace reader {
/** @brief One selectable remote row; indices refer to its owning state's immutable feed. */
struct OpdsRow {
  enum class Kind {
    CATALOGUE,
    ENTRY,
    DOWNLOAD
  }; ///< Selection semantics; downloads require a second activation.
  Kind kind{};                 ///< Operation performed on activation.
  std::string title;           ///< Plain display label.
  std::string url;             ///< Catalogue address for saved-root rows.
  std::size_t entry{}, link{}; ///< Indices within the owning feed.
  std::uint64_t catalogueId{}; ///< Stable saved-catalogue ID for manager rows.
};

/** @brief Owning immutable worker result. No UI or network handles are retained. */
struct OpdsState {
  std::shared_ptr<const OpdsFeed> feed; ///< Current parsed page, if any.
  std::vector<OpdsRow> rows;            ///< Bounded selection list, at most 200 feed entries or 32 saved roots.
  std::string title{"OPDS catalogues"}, catalogue, searchTemplate, searchDescription, error,
    status{"Ready"};                       ///< Plain metadata/status.
  std::filesystem::path acquired;          ///< Last successfully registered local copy.
  std::uint64_t revision{}, acquisition{}; ///< Publication and acquisition event generations.
  std::size_t selectedRow{};               ///< Suggested selection after restoring an in-memory parent page.
  bool canRetry{};                         ///< A failed, non-acquisition request can be repeated explicitly.
  bool busy{}, formats{};                  ///< Active work and format-choice page flags.
  bool manager{true}, canBack{}, canSearch{}, canNext{}, canPrevious{}; ///< Page capabilities.
  std::uint64_t saveTicket{};       ///< Exact accepted Save operation; zero for other operations.
  std::uint64_t savedCatalogueId{}; ///< Suggested manager selection after saving.
};

/** @brief Lazy single-worker public OPDS 1.2 browser and explicit acquisition service.
 * Callbacks run serialized under its mutex, must be prompt/non-reentrant, and may capture only
 * worker-safe values such as a Scheduler Publisher. Destruction cancels and joins its own worker.
 * Native DNS/filesystem cancellation is cooperative. Initial database failure requires restart.
 */
class OpdsService {
public:
  /** @param database Existing library SQLite path or :memory:.
   * @param downloads Explicit acquisition directory; empty disables downloads (e.g. --no-state).
   * @param http Finite feed/transport bounds. Downloads use a separate 128 MiB body bound.
   */
  OpdsService(std::filesystem::path database, std::filesystem::path downloads, HttpLimits http = {});
  ~OpdsService(); ///< Cancel and join only the owned worker.
  /** @brief Start lazily; no I/O before this call. */
  void start();
  /** @param callback Owning snapshot observer, or empty to disconnect. Current snapshot is sent immediately. */
  void observe(std::function<void(std::shared_ptr<const OpdsState>)> callback);
  /** @return Current owning immutable state, without I/O. */
  std::shared_ptr<const OpdsState> snapshot() const;
  /** @param url Explicit public catalogue root; successful loading saves it, without credentials. */
  void connect(std::string url);
  /** @param row Selected visible row. @param revision Expected immutable page generation; stale rows are ignored. */
  void activate(std::size_t row, std::uint64_t revision);
  /** @param terms Explicit UTF-8 search query, at most 512 bytes. */
  void search(std::string terms);
  /** @param direction Negative selects previous; positive selects next advertised feed page. */
  void page(int direction);
  /** @brief Return to the previous in-memory page; history is bounded to 16 pages. */
  void back();
  /** @brief Show saved roots without contacting any server. */
  void home();
  /** @brief Queue an offline bookmark update in the manager.
   * @param title Owning display name, independent of the server feed name.
   * @param url Owning catalogue address, validated on the worker.
   * @param id Saved identity to update, or zero to create/update by URL.
   * @return Positive Save ticket, or empty when busy/outside the manager or tickets are exhausted.
   */
  std::optional<std::uint64_t> saveCatalogue(std::string title, std::string url, std::uint64_t id = 0);
  /** Remove a manager row only if its revision is still current. */
  void removeCatalogue(std::size_t row, std::uint64_t revision);
  /** @brief Cancel active and queued work; keep the last successful page. */
  void cancel();
  /** @brief Repeat the last failed feed request without changing the retained page.
   * Ignored while busy or when no retryable failure exists. Never repeats an acquisition or bookmark write.
   */
  void retry();

private:
  enum class Operation {
    HOME,
    CONNECT,
    ACTIVATE,
    SEARCH,
    NEXT,
    PREVIOUS,
    BACK,
    SAVE,
    REMOVE,
    RETRY
  };

  struct Job {
    Operation operation{};
    std::string text;
    std::size_t row{};
    std::uint64_t revision{};
    std::string title;
    std::uint64_t catalogueId{}, saveTicket{};
  };

  void submit(Job job);
  void publish(std::shared_ptr<const OpdsState> state);
  void run(std::stop_token stop) noexcept;
  std::filesystem::path database_, downloads_;
  HttpLimits http_;
  mutable std::mutex mutex_;
  std::condition_variable_any wake_;
  std::function<void(std::shared_ptr<const OpdsState>)> observer_;
  std::shared_ptr<const OpdsState> state_{std::make_shared<OpdsState>()};
  std::optional<Job> pending_;
  std::uint64_t saveTicket_{};
  std::stop_source jobStop_;
  std::jthread worker_;
};
} // namespace reader
