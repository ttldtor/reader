// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "page_source.hpp"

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
  DIRECTORY,
  CBR,
  CB7
};

/** @brief Compatibility name for raster-comic page descriptors. */
using ComicPageInfo = PageInfo;

/** @brief Positive limits for source indexing and one encoded page read. */
struct ComicLimits {
  std::size_t maxPages{100000};                ///< Maximum indexed archive entries or folder files.
  std::size_t maxPageBytes{32 * 1024 * 1024};  ///< Maximum owned encoded bytes returned for one page.
  std::size_t maxIndexBytes{64 * 1024 * 1024}; ///< Maximum metadata charge per index/archive operation.
  std::uintmax_t maxArchiveBytes{16ULL * 1024 * 1024 *
                                 1024};                 ///< Maximum archive file length, independent of page bytes.
  std::size_t maxRarDictionaryBytes{256 * 1024 * 1024}; ///< Dictionary admission, not a hard library RSS cap.
  std::uintmax_t maxRarWorkBytes{1024ULL * 1024 *
                                 1024}; ///< Input, admitted decoded/discarded bytes and cursor steps per operation.
  std::size_t maxRarHeaderBytes{2 * 1024 * 1024}; ///< Maximum individual RAR header admitted before library parsing.
  std::size_t maxSevenZipMemoryBytes{256 * 1024 * 1024};      ///< Per-operation 7z allocator budget, including LZMA.
  std::uintmax_t maxSevenZipWorkBytes{1024ULL * 1024 * 1024}; ///< 7z input, decoded data and cursor work per operation.
};

/** @brief Immutable page index with bounded, independent worker-side reads.
 * The source owns metadata, never all encoded pages. Distinct readPage calls may
 * run concurrently: no archive/file cursor is shared. Filesystem I/O belongs to
 * explicit open/read operations, never a model snapshot read or paint callback.
 * RAR4 solid archives are unsupported. Reading a later solid RAR5 page may decode
 * bounded preceding members again. Dictionary/work admission does not cap all
 * libarchive allocations or interrupt a codec/blocked OS call mid-operation.
 */
class ComicSource : public PageSource {
public:
  ~ComicSource() override = default; ///< Destroy metadata on the final owner's thread.
  /** @return Canonical source path borrowed until this source is destroyed. */
  virtual const std::filesystem::path &sourcePath() const noexcept = 0;
  /** @return UTF-8 display title borrowed until this source is destroyed. */
  virtual const std::string &title() const noexcept = 0;
  /** @return ZIP/RAR/7z archive or directory source kind. */
  virtual ComicKind kind() const noexcept = 0;
  /** @return Source format corresponding to the concrete comic container kind. */
  BookFormat format() const noexcept override;
  /** @brief Decode an admitted encoded page without an intermediate encoded-image conversion.
   * The inherited PageSource pixel-admission, cancellation and ownership contract applies.
   */
  std::shared_ptr<const RgbImage> renderPage(std::size_t index, const Limits &limits, const PagePixelAdmission &admit,
                                             std::stop_token stop = {}) const override;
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

/** @param path Explicit user input path; directories and content-detected ZIP/RAR/7z comics are recognized.
 * @return Whether this path selects a comic source; performs bounded header/ZIP-marker I/O.
 * Throws ReaderError on I/O, probe limits or encrypted/corrupt format markers.
 */
bool isComicPath(const std::filesystem::path &path);

/** @param path Existing ZIP/RAR/7z comic archive or image folder; no archive files are extracted to disk.
 * @param limits Positive metadata, entry, file and encoded-page bounds.
 * @return Owning immutable source with a naturally ordered, nonempty page index.
 * Throws ReaderError on unsupported/empty/unsafe/corrupt input or I/O, std::bad_alloc on allocation failure.
 */
std::shared_ptr<const ComicSource> openComic(const std::filesystem::path &path, ComicLimits limits = {});
} // namespace reader
