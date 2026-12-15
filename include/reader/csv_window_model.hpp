// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "csv_file.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <portals/model.hpp>
#include <portals/source_budget.hpp>
#include <string>
#include <string_view>
#include <vector>

namespace reader {
/** @brief One finite snapshot row borrowing a complete immutable CSV record.
 *
 * The row never owns cells and remains immutable while its owning CsvWindowModel
 * snapshot is alive. All reachable fields are safe for concurrent read-only access.
 * No source I/O, decoding, mutation or SourceBudget credit transfer occurs.
 */
struct CsvTableRow {
  /** @brief Complete unescaped record borrowed from the pinned window.
   *
   * Lifetime: non-null and valid while the owning CsvWindowModel snapshot or a copied
   * CsvWindow pin keeps the backing window alive; callers must not retain it beyond
   * that owner. Thread: immutable and safe for concurrent reads. Errors: none; the
   * pointer is set only by CsvWindowModel::create. Credit: the backing window retains
   * its SourceCredit; this field owns no storage or credit.
   */
  const CsvFileRecord *record;
};

/** @brief Finite immutable Portals model snapshot over one sealed CSV window.
 *
 * The logical row count is exactly the admitted window row count, never an inferred or
 * unbounded file total. Every row points at complete immutable cells retained by the
 * owning CsvWindow pin. Creation privately reserves SourceCredit from the window's
 * shared budget for model metadata and ModelRow storage before that storage grows, and
 * retains the credit until the row vector and retained window pin are destroyed. All
 * read-only operations are worker-safe and perform no source I/O or read-job I/O.
 * Final destruction is safe on any thread. modelRevision is a caller-managed, nonzero,
 * strictly increasing finite snapshot replacement version; it is not inferred from the
 * source or document revision.
 */
class CsvWindowModel final : public portals::ModelSnapshot<CsvTableRow> {
public:
  /** @brief Build one immutable snapshot over a sealed CSV window.
   *
   * @param window Non-null sealed window whose rows, cells and shared budget are
   * retained by the returned snapshot.
   * @param modelRevision Nonzero caller-managed strictly increasing finite snapshot
   * replacement version; callers advance it for each published replacement. It is not
   * a guessed source or document revision.
   * @return Owning immutable snapshot; its rowCount() equals window->rows().size().
   * @throws ReaderError ErrorCode::INVALID_DOCUMENT if @p window is null, @p
   * modelRevision is zero, or the window has a zero sourceEpoch or no budget root.
   * @throws ReaderError ErrorCode::LIMIT_EXCEEDED if checked metadata/vector storage
   * arithmetic or ordinal+1 RowId formation overflows, or the shared budget rejects the
   * reservation before allocation.
   * @throws std::bad_alloc if the snapshot or ModelRow vector allocation fails.
   * @note Thread-safe and callable from any worker or UI thread; performs no source
   * I/O, decoding or read job. Lifetime: the snapshot owns the window pin and remains
   * immutable after construction; returned ownership shares the same window and rows.
   * Credit: reserves metadata and vector capacity from window->budget() before growth
   * and retains that SourceCredit until the vector and window member are destroyed.
   */
  static std::shared_ptr<const CsvWindowModel> create(std::shared_ptr<const CsvWindow> window,
                                                      std::uint64_t modelRevision);

  /** @brief Destroy the snapshot and release its reservation after owned storage.
   *
   * Lifetime: the ModelRow vector is destroyed before the retained window pin and then
   * the SourceCredit reservation is returned. Thread: final destruction is safe on any
   * thread. Errors: none; no I/O or UI callback is performed.
   */
  ~CsvWindowModel() override = default;

  /** @brief Copying is unsupported; snapshots are shared immutably by shared_ptr.
   *
   * @param other Snapshot that is never copied; no ownership or credit is transferred.
   * Lifetime: no copy exists. Thread: no operation occurs. Errors: none. Credit: no
   * reservation is duplicated.
   */
  CsvWindowModel(const CsvWindowModel &other) = delete;

  /** @brief Copy assignment is unsupported; snapshots are immutable.
   *
   * @param other Snapshot that is never assigned; no ownership or credit is transferred.
   * @return No assignable value. Lifetime: no assignment occurs. Thread: no operation
   * occurs. Errors: none. Credit: no reservation is transferred.
   */
  CsvWindowModel &operator=(const CsvWindowModel &other) = delete;

  /** @brief Observe the owning pin to the immutable source window.
   *
   * @return Owning shared_ptr preserving the same window, complete rows, cells and its
   * SourceCredit until the final returned or model pin is released. The returned copy
   * may outlive this snapshot.
   * @note Thread: safe for concurrent const calls from any thread. Lifetime: the
   * returned pin keeps the window and its rows alive. Errors: none, noexcept. Credit:
   * the window reservation remains retained while the returned pin is alive; the model
   * continues to retain its own reservation.
   */
  std::shared_ptr<const CsvWindow> window() const noexcept;

  /** @brief Borrow one bounded half-open interval of snapshot rows.
   *
   * @param range Half-open logical window interval; direct callers are bounds checked
   * against rowCount() without arithmetic overflow.
   * @return READY with exactly range.count borrowed rows when in bounds, including an
   * empty interval at rowCount(); otherwise FAILED with empty rows and snapshot-owned
   * error text. Returned rows borrow this snapshot/window and must not outlive it.
   * @throws No exception is thrown for invalid bounds; no allocation is performed.
   * @note Thread: safe for concurrent const calls from any thread. Lifetime: the
   * returned span remains valid while this snapshot and its window stay alive. Errors:
   * invalid ranges are explicit FAILED results, not exceptions. Credit: the borrowing
   * snapshot retains the reservation; returned rows own no storage or credit. No I/O,
   * read job, mutation or cache access occurs.
   */
  portals::ModelRows<CsvTableRow> read(portals::RowRange range) const override;

  /** @brief Resolve a full stable row identity within this finite window.
   *
   * @param id Full RowId whose value is record.ordinal + 1 and whose generation is the
   * window's nonzero sourceEpoch; zero components or a foreign generation are absent.
   * @return FOUND with the zero-based window index when present; otherwise NOT_FOUND.
   * UNSUPPORTED is never returned. No storage is borrowed by the result and no argument
   * is retained.
   * @throws No exception is thrown; invalid or missing identities return NOT_FOUND
   * without arithmetic overflow.
   * @note Thread: safe for concurrent const calls from any thread. Lifetime: the
   * result owns nothing and borrows nothing. Errors: malformed or absent identities are
   * explicit NOT_FOUND results. Credit: the snapshot retains the reservation; lookup
   * transfers no ownership or credit. No I/O, read job, allocation or mutation occurs.
   */
  portals::RowLookup locateRow(portals::RowId id) const override;

private:
  CsvWindowModel(std::uint64_t modelRevision, portals::SourceCredit credit, std::shared_ptr<const CsvWindow> window,
                 std::vector<portals::ModelRow<CsvTableRow>> rows);

  // Declared before owned storage so the reservation is released only after the
  // row vector and retained window pin are destroyed.
  portals::SourceCredit credit_;
  std::shared_ptr<const CsvWindow> window_;
  std::vector<portals::ModelRow<CsvTableRow>> rows_;
};

/** @brief Build a bounded owning display preview of one full CSV cell.
 *
 * The input cell is never modified, replaced or truncated in place. At most @p maxBytes
 * source bytes from its beginning are copied and that prefix is shortened to a complete
 * UTF-8 scalar boundary before calling reader::sanitizeText. CR, LF and TAB in the
 * retained prefix are rendered as visible two-character escapes "\\r", "\\n" and "\\t";
 * other terminal controls are sanitized by reader::sanitizeText. When source bytes
 * remain after the prefix at the scalar boundary, visible UTF-8 U+2026 HORIZONTAL
 * ELLIPSIS is appended to the owning result. It supports any full stored cell; column
 * paging remains the caller's responsibility.
 *
 * @param cell Borrowed complete cell; only read during this call, never retained or
 * copied wholesale when @p maxBytes truncates it.
 * @param maxBytes Maximum source bytes copied before scalar-boundary truncation; zero
 * retains no source byte and still appends the visible ellipsis for a nonempty cell.
 * Escapes and the ellipsis can make the returned display byte count larger than this
 * source-byte bound.
 * @return Owning sanitized UTF-8 preview; empty for an empty cell or a non-cut prefix
 * that sanitizes to empty.
 * @throws ReaderError ErrorCode::INVALID_DOCUMENT if the retained prefix is invalid
 * UTF-8, or ErrorCode::LIMIT_EXCEEDED if the retained escaped prefix exceeds
 * reader::sanitizeText's segmentation limit.
 * @throws std::bad_alloc if preview allocation fails.
 * @note Thread: pure helper with no shared mutable state, safe for concurrent calls
 * from any thread. Lifetime: the input borrow ends when this call returns and the
 * caller owns the returned string. Errors: malformed retained text is reported by
 * reader::sanitizeText. Credit: consumes no SourceBudget credit and performs no I/O.
 */
std::string csvCellPreview(std::string_view cell, std::size_t maxBytes = 256);
} // namespace reader
