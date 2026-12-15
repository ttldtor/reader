// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "delimited_text.hpp"
#include "text_file.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace reader {
/** @brief One complete owning CSV record with proven original-file coordinates. */
struct CsvFileRecord {
  std::uint64_t ordinal{};    ///< Zero-based globally proven record ordinal, never a local window index.
  std::uint64_t byteOffset{}; ///< First original encoded byte after any preceding BOM/record terminator.
  DelimitedTextRecord cells;  ///< Complete unescaped UTF-8 cells; display previews must not mutate these values.
};

/** @brief Immutable window identity and proven navigation facts. */
struct CsvWindowInfo {
  portals::DocumentRevision revision;   ///< Exact sealed source namespace and data revision.
  std::uint64_t sourceEpoch{};          ///< Caller-supplied nonzero row-identity generation for this source revision.
  std::uint64_t navigationGeneration{}; ///< Nonzero request generation; stale UI delivery must reject mismatches.
  std::uint64_t firstRecord{};          ///< Requested/proven global ordinal of the first admitted record.
  std::uint64_t nextRecordOffset{};     ///< Proven start of the next record, or exact EOF when finalEnd is true.
  bool finalEnd{};                      ///< True only after decoding/parser finish and successful source seal.
  std::optional<std::uint64_t> totalRecords; ///< Exact global count only after a sequentially proven EOF.
};

namespace detail {
struct CsvFileState;
}

/** @brief Independently readable complete finite record window retaining its aggregate credit.
 * Rows, cells and metadata are immutable after construction. A final pin may die on any thread.
 * The root reserves the window allowance before its vector/cell ownership grows; releasing an
 * old UI snapshot does not release this credit while another model/publication still pins it.
 */
class CsvWindow final {
public:
  /** @brief Observe complete admitted rows without I/O, allocation or mutation.
   * @return Borrow valid while this window pin is retained; at most configured maxRecords.
   */
  std::span<const CsvFileRecord> rows() const noexcept;
  /** @brief Observe sealed source/navigation identity and count/EOF proof.
   * @return Immutable metadata borrowed through this window's lifetime.
   */
  const CsvWindowInfo &info() const noexcept;
  /** @brief Share the same root for bounded model/preview allocations.
   * @return Owning aggregate root; no source access or new root is created.
   */
  std::shared_ptr<portals::SourceBudget> budget() const noexcept;
  /** @brief Observe the window's admitted storage allowance.
   * @return Reserved bytes retained until the final window pin is released; not process RSS.
   */
  std::size_t retainedBytes() const noexcept;

private:
  friend struct detail::CsvFileState;
  CsvWindow(portals::SourceCredit credit, std::shared_ptr<portals::SourceBudget> budget, CsvWindowInfo info,
            std::vector<CsvFileRecord> rows);

  portals::SourceCredit credit_; // Rows are destroyed before their credit is returned.
  std::shared_ptr<portals::SourceBudget> budget_;
  CsvWindowInfo info_;
  std::vector<CsvFileRecord> rows_;
};

/** @brief Independent row, owned-capacity and per-advance work bounds. */
struct CsvFileOptions {
  DelimitedTextDelimiter delimiter{DelimitedTextDelimiter::COMMA}; ///< Explicit comma or tab; no dialect guessing.
  DelimitedTextLimits parser{64 * 1024, 256 * 1024, 1024}; ///< UTF-8 field/record byte bounds and full column count.
  std::size_t maxRecords{64};                              ///< Positive admitted rows per window, at most 64.
  std::size_t maxWindowBytes{2 * 1024 * 1024}; ///< Total retained row/cell/vector capacity, including metadata.
  std::size_t maxWindowCells{4096};            ///< Total complete cells admitted by one window.
  std::size_t parserBytes{2 * 1024 * 1024};    ///< Conservative active-parser/one-overflow-record reservation.
  std::size_t workBytes{64 * 1024};            ///< Positive original-byte admission quota per advance.
  std::size_t maxCheckpoints{128};             ///< Positive bounded record-aware checkpoint count.
};

/** @brief One semantic window request; arbitrary far records may require incremental prefix replay. */
struct CsvWindowRequest {
  std::uint64_t firstRecord{}; ///< Desired zero-based ordinal; a global total is not inferred from this value.
  std::uint64_t generation{1}; ///< Nonzero navigation generation; changing it supersedes unfinished prior work.
  bool operator==(const CsvWindowRequest &) const noexcept = default; ///< @return Exact request equality.
};

/** @brief Explicit bounded worker progress, independent of total file size. */
enum class CsvReadState {
  PENDING, ///< Work quota ended; repeat advance with the same request on a worker.
  READY,   ///< A complete sealed immutable window is available.
  END      ///< Requested ordinal is beyond proven EOF; retain the previously accepted window.
};

/** @brief Owning typed failure; a failed/abandoned quantum publishes no provisional rows/checkpoints. */
struct CsvReadFailure {
  ErrorCode code{ErrorCode::INVALID_DOCUMENT};       ///< Reader-facing failure category.
  std::string message;                               ///< Owning bounded diagnostic, with no borrowed provider/UI data.
  std::optional<portals::DocumentError> sourceCause; ///< Exact SDK/native/admission/cancellation cause when present.
  std::optional<portals::DocumentDecodeResult> decodeCause; ///< Original-byte malformed interval when present.
};

/** @brief One worker result; READY owners may be handed to the UI only after generation/revision checks. */
struct CsvReadProgress {
  CsvReadState state{CsvReadState::PENDING}; ///< Explicit completion or ordinary continuation.
  portals::DocumentRevision revision;        ///< Pinned exact revision once inspected; zero before observation.
  std::uint64_t sourceEpoch{};               ///< Same nonzero epoch used for rows in the result.
  std::uint64_t navigationGeneration{};      ///< Request generation; compare before UI publication.
  std::uint64_t targetRecord{};              ///< Requested ordinal, kept 64-bit even while scanning an earlier prefix.
  std::uint64_t scannedByteOffset{};         ///< Proven original-byte scan progress; never a guessed total count.
  std::optional<std::uint64_t> byteExtent;   ///< Exact source extent when observed, or unknown.
  std::optional<std::uint64_t> totalRecords; ///< Exact only after sequential EOF proof.
  std::shared_ptr<const CsvWindow> window;   ///< Present for READY; no provisional mutable parser storage escapes.
};

/** @brief Cold CSV reader with bounded record-aware checkpoints and one serialized worker operation.
 * Source creation stays on the UI thread; advance is worker-only and performs bounded I/O/decode/parse.
 * Calls may move between workers when serialized. Native read batches never escape their creating call.
 * Each quantum seals before exposing rows or new checkpoints. Source revision changes fail explicitly;
 * construct a new reader with a new sourceEpoch before accepting rows from that new revision.
 * The UI/model never calls advance from measure/paint/read; it only observes a pinned CsvWindow.
 */
class CsvFileReader final {
public:
  /** @brief Create a cold owner and reserve bounded mandatory reader/index metadata.
   * @param source Existing strict bounded text source on Reader's shared root; must support sealed read batches.
   * @param sourceEpoch Caller-supplied nonzero row identity generation, distinct after source replacement.
   * @param options Positive compatible parser/window/work/checkpoint bounds.
   * @return Owning reader; no inspect/read/decoder/parser callback is performed here.
   * @throws ReaderError On invalid/unsupported options or failed source-budget admission.
   */
  static std::shared_ptr<CsvFileReader> create(TextFileSource source, std::uint64_t sourceEpoch,
                                               CsvFileOptions options = {});
  /** @brief Release worker-safe storage; no native batch or mutable UI owner is retained. */
  ~CsvFileReader();
  CsvFileReader(const CsvFileReader &) = delete;            ///< Copying mutable scan state is unsupported.
  CsvFileReader &operator=(const CsvFileReader &) = delete; ///< @return Not assignable.

  /** @brief Advance one quota of the requested record window on a worker.
   * @param request Same request resumes work; a new generation retires earlier unfinished work.
   * @param stop Cooperative cancellation; cancelled/seal-failed work produces no ready window.
   * @return PENDING, READY or END, or a typed source/decoder/parser/budget/affinity failure.
   * Concurrent/reentrant calls fail without starting a second read job. Distant Prev/End may
   * replay from an earlier retained record checkpoint; time is not bounded by the window size.
   */
  std::expected<CsvReadProgress, CsvReadFailure> advance(CsvWindowRequest request, std::stop_token stop = {});

private:
  explicit CsvFileReader(std::unique_ptr<detail::CsvFileState> state);
  std::unique_ptr<detail::CsvFileState> state_;
};
} // namespace reader
