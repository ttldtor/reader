// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "reader/document.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace reader {
/** @brief Explicit separator between cells in a delimited text stream. */
enum class DelimitedTextDelimiter {
  COMMA, ///< ASCII comma (',').
  TAB    ///< ASCII horizontal tab ('\t').
};

/** @brief Inclusive resource limits for incremental delimited text parsing.
 *
 * A record's raw byte count includes delimiters and quote syntax but excludes its CR/LF/CRLF terminator.
 */
struct DelimitedTextLimits {
  std::size_t maxFieldBytes = 1024 * 1024;      ///< Maximum payload bytes in one cell after quote unescaping.
  std::size_t maxRecordBytes = 4 * 1024 * 1024; ///< Maximum raw bytes per record, excluding its terminator.
  std::size_t maxColumns = 1024;                ///< Maximum cells in one record, including trailing empty cells.
};

/** @brief Owning cell text of one completed delimited text record. */
using DelimitedTextRecord = std::vector<std::string>;

/** @brief Synchronous sink that receives ownership of each completed record. */
using DelimitedTextSink = std::function<void(DelimitedTextRecord)>;

/** @brief Incremental RFC 4180-style CSV/TSV parser over already-decoded UTF-8 bytes.
 *
 * The parser accepts explicit comma or tab delimiters, doubled quotes inside quoted cells, separators and
 * all of CRLF, CR, or LF record boundaries. Quoted newlines and all other payload bytes are preserved
 * exactly. It performs no charset detection, UTF-8 validation, BOM removal, formula evaluation,
 * whitespace trimming, or newline normalization.
 *
 * Records are delivered synchronously to the sink as owning values; the parser retains only the current
 * bounded field and record. Chunk spans are borrowed only for the duration of feed(), and no chunk or
 * emitted-record storage is retained by the parser after the callback returns. The sink may keep or move
 * received records and is responsible for their lifetime.
 *
 * A parser is single-threaded and not reentrant: the caller must serialize feed() and finish(), and the
 * sink must not invoke feed() or finish() on the same parser. The parser must remain alive for the entire
 * feed() or finish() call, including every synchronous sink callback it invokes.
 *
 * Precondition rejections (reentrant use, a failed parser, or a finished parser) throw
 * ReaderError(ErrorCode::INVALID_DOCUMENT) without changing parser state. In particular, if a sink
 * invokes feed() or finish() reentrantly and catches that exception, the outer call can continue
 * normally. Any exception raised while processing input (binary NUL, malformed or unterminated quotes,
 * or exceeded limits) or escaping from the sink puts the parser in a terminal failed state; records
 * already delivered before that failure remain delivered. After a successful finish(), further calls
 * also fail without changing state.
 */
class DelimitedTextParser {
public:
  /** @brief Constructs a parser for an explicit delimiter and bounded streaming configuration.
   * @param delimiter Explicit comma or tab cell delimiter.
   * @param sink Synchronous owning-record callback invoked for every complete record.
   * @param limits Positive field, record, and column bounds enforced before storage grows.
   * @throws ReaderError ErrorCode::INVALID_DOCUMENT if @p delimiter is unknown, @p sink is empty, or
   * any limit is zero.
   */
  DelimitedTextParser(DelimitedTextDelimiter delimiter, DelimitedTextSink sink, DelimitedTextLimits limits = {});
  /** @brief Destroys the parser; an unfinished record is discarded without invoking the sink. */
  ~DelimitedTextParser() = default;
  /** @brief Copying would duplicate streaming state; disabled. */
  DelimitedTextParser(const DelimitedTextParser &) = delete;
  /** @brief Copy assignment would duplicate streaming state; disabled. */
  DelimitedTextParser &operator=(const DelimitedTextParser &) = delete;
  /** @brief Moving would invalidate active sink/reentrancy state; disabled. */
  DelimitedTextParser(DelimitedTextParser &&) = delete;
  /** @brief Move assignment would invalidate active sink/reentrancy state; disabled. */
  DelimitedTextParser &operator=(DelimitedTextParser &&) = delete;

  /** @brief Consumes one borrowed byte chunk and emits every record completed within it.
   * @param bytes Borrowed bytes that must remain valid only for this call; retained payload is copied.
   * @throws ReaderError ErrorCode::INVALID_DOCUMENT for binary NUL or malformed quotes (terminal failure),
   * or for reentrant use or use after finish/failure (precondition rejection, state unchanged).
   * @throws ReaderError ErrorCode::LIMIT_EXCEEDED when a field, record, or column limit is exceeded.
   * @throws Any exception escaping from the sink; the parser then enters its terminal failed state.
   * @note The parser must stay alive for this entire call, including sink callbacks. On success the sink is
   * invoked synchronously zero or more times with owning records it may retain.
   */
  void feed(std::span<const std::uint8_t> bytes);

  /** @brief Signals end of input and emits the final non-terminated record, if any.
   * @throws ReaderError ErrorCode::INVALID_DOCUMENT for an unterminated quoted field (terminal failure), or
   * for reentrant use or use after finish/failure (precondition rejection, state unchanged).
   * @throws ReaderError ErrorCode::LIMIT_EXCEEDED when the final field or record exceeds a configured limit.
   * @throws Any exception escaping from the sink; the parser then enters its terminal failed state.
   * @note An empty stream or a stream ending in a record terminator emits no extra record. The parser must
   * stay alive for this entire call, including any sink callback.
   */
  void finish();

private:
  enum class CellState {
    AT_CELL_START,
    UNQUOTED,
    QUOTED,
    AFTER_QUOTE
  };

  void beginCall();
  void process(std::span<const std::uint8_t> bytes);
  void consumeByte(std::uint8_t raw);
  void countRecordByte();
  void appendFieldByte(char byte);
  void appendField();
  void appendDelimitedField();
  void terminateRecord();
  void emitRecord();

  char delimiter_{};
  DelimitedTextLimits limits_{};
  DelimitedTextSink sink_;
  DelimitedTextRecord cells_;
  std::string field_;
  std::size_t recordBytes_{};
  CellState state_{CellState::AT_CELL_START};
  bool recordStarted_{};
  bool skipLf_{};
  bool active_{};
  bool finished_{};
  bool failed_{};
};
} // namespace reader
