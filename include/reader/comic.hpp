// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "document.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace reader {
/** @brief Indexed containers whose reading order consists of raster pages. */
enum class ComicKind {
  CBZ,
  DIRECTORY
};

/** @brief One immutable encoded page descriptor; no image bytes are retained here. */
struct ComicPageInfo {
  std::string id;                ///< Normalized relative UTF-8 member name, stable within this source.
  std::uintmax_t encodedBytes{}; ///< Validated encoded byte count captured during indexing.
};

/** @brief Positive limits for source indexing and one encoded page read. */
struct ComicLimits {
  std::size_t maxPages{100000};                               ///< Maximum indexed archive entries or folder files.
  std::size_t maxPageBytes{32 * 1024 * 1024};                 ///< Maximum owned encoded bytes returned for one page.
  std::size_t maxIndexBytes{64 * 1024 * 1024};                ///< Maximum metadata charge per index/archive operation.
  std::uintmax_t maxArchiveBytes{16ULL * 1024 * 1024 * 1024}; ///< Maximum CBZ file length, independent of page bytes.
};

/** @brief Immutable page index with bounded, independent worker-side reads.
 * The source owns metadata, never all encoded pages. Distinct readPage calls may
 * run concurrently: no archive/file cursor is shared. Filesystem I/O belongs to
 * explicit open/read operations, never a model snapshot read or paint callback.
 */
class ComicSource {
public:
  virtual ~ComicSource() = default; ///< Destroy metadata on the final owner's thread.
  /** @return Canonical source path borrowed until this source is destroyed. */
  virtual const std::filesystem::path &sourcePath() const noexcept = 0;
  /** @return UTF-8 display title borrowed until this source is destroyed. */
  virtual const std::string &title() const noexcept = 0;
  /** @return CBZ archive or directory source kind. */
  virtual ComicKind kind() const noexcept = 0;
  /** @return Naturally ordered immutable descriptors borrowed while this source remains alive. */
  virtual std::span<const ComicPageInfo> pages() const noexcept = 0;
  /** @return Stable metadata fingerprint used to detect index changes; not a cryptographic digest. */
  virtual std::uint64_t fingerprint() const noexcept = 0;
  /** @param index Zero-based index into pages().
   * @param stop Cooperative cancellation checked between bounded reads; cannot interrupt a blocked OS call.
   * @return Independently owned encoded page bytes, never a borrowed parser buffer.
   * Throws ReaderError for invalid index, cancellation, source changes, corrupt/unsafe data or I/O;
   * allocation failure remains std::bad_alloc. Encoded size is checked before allocation.
   */
  virtual std::vector<std::uint8_t> readPage(std::size_t index, std::stop_token stop = {}) const = 0;
};

/** @param path Explicit user input path; directories and .cbz are recognized.
 * @return Whether this path selects a comic source; may perform filesystem metadata I/O.
 * Throws ReaderError if path metadata cannot be inspected.
 */
bool isComicPath(const std::filesystem::path &path);

/** @param path Existing CBZ archive or image folder; no archive files are extracted to disk.
 * @param limits Positive metadata, entry, file and encoded-page bounds.
 * @return Owning immutable source with a naturally ordered, nonempty page index.
 * Throws ReaderError on unsupported/empty/unsafe/corrupt input or I/O, std::bad_alloc on allocation failure.
 */
std::shared_ptr<const ComicSource> openComic(const std::filesystem::path &path, ComicLimits limits = {});
} // namespace reader
