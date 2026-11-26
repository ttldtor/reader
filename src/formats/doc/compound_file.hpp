// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

namespace reader::formats::doc {
/** @brief Logical input, allocation and cumulative work bounds for one CFB reader. */
struct CompoundLimits {
  std::size_t maxInputBytes = 64 * 1024 * 1024;   ///< Maximum borrowed input size in bytes.
  std::size_t maxDirectoryEntries = 100000;       ///< Includes unused directory slots.
  std::size_t maxStreamBytes = 128 * 1024 * 1024; ///< Maximum requested stream or root mini stream bytes.
  std::size_t maxReadBytes = 128 * 1024 * 1024;   ///< Sum of requested stream bytes, including repeated reads.
  std::size_t maxChainSteps = 8 * 1024 * 1024;    ///< Aggregate sector and directory traversal steps.
};

/** @brief Bounded synchronous, root-scoped CFB v3/v4 stream reader.
 * The immutable input is borrowed and must outlive this object and all its calls.
 * No files, callbacks, external objects or macros are opened or executed.
 * A final data sector may omit unused padding if every declared payload byte exists;
 * FAT/DIFAT/directory/miniFAT metadata sectors must be complete.
 * Only ASCII case folding is used; known Word stream names are ASCII.
 * Calls are not thread-safe. Invalid structure throws ReaderError(INVALID_DOCUMENT);
 * exhausted admission or traversal bounds throw ReaderError(LIMIT_EXCEEDED).
 */
class CompoundFile {
public:
  /** @param bytes Immutable complete CFB input, borrowed for this object's lifetime.
   * @param limits Logical input, stream, allocation and cumulative work limits.
   */
  explicit CompoundFile(std::span<const std::uint8_t> bytes, CompoundLimits limits = {});
  ~CompoundFile();
  CompoundFile(const CompoundFile &) = delete;
  CompoundFile &operator=(const CompoundFile &) = delete;

  /** @param name Literal UTF-16 name of an immediate root stream.
   * @return Whether a root stream exists; nested storage entries cannot shadow it.
   */
  bool hasStream(std::u16string_view name) const;
  /** @param name Literal UTF-16 name of an immediate root stream.
   * @return Owned exact stream bytes; independent of the CFB and input lifetime.
   * Missing streams throw INVALID_DOCUMENT. Failed reads publish no partial result;
   * admission and work already consumed are not refunded.
   */
  std::vector<std::uint8_t> readStream(std::u16string_view name);

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};
} // namespace reader::formats::doc
