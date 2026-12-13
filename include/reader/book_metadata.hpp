// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <filesystem>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

namespace reader {
/** @brief An embedded identifier, without an assertion of edition or content identity. */
struct MetadataIdentifier {
  std::string scheme; ///< Declared scheme, such as ISBN; empty when unspecified.
  std::string value;  ///< Owning, bounded UTF-8 identifier.
};

/** @brief Owning bibliographic hints; equal fields never imply equal books. */
struct BookMetadata {
  /** @brief Construct empty metadata; checked-container setup may allocate. */
  BookMetadata() = default;

  /** @param other Metadata to copy into independently owned storage. */
  BookMetadata(const BookMetadata &other) = default;

  /** @param other Metadata to copy. @return This metadata; allocation failure propagates. */
  BookMetadata &operator=(const BookMetadata &other) = default;

  /** @param other Metadata whose storage is transferred; checked-container setup may allocate. */
  BookMetadata(BookMetadata &&other) noexcept(false) {
    // Empty vectors establish their own checked-container proxies before swapping.
    *this = std::move(other);
  }

  /** @param other Metadata to exchange with this value, without allocating.
   * @return This metadata; other retains this value's previous fields.
   */
  BookMetadata &operator=(BookMetadata &&other) noexcept {
    title.swap(other.title);
    authors.swap(other.authors);
    series.swap(other.series);
    volume.swap(other.volume);
    language.swap(other.language);
    format.swap(other.format);
    identifiers.swap(other.identifiers);
    std::swap(embedded, other.embedded);
    diagnostic.swap(other.diagnostic);

    return *this;
  }

  std::string title;                           ///< Embedded title, or sanitized filename stem.
  std::vector<std::string> authors;            ///< Authors in declared order.
  std::string series;                          ///< Declared series name, when available.
  std::string volume;                          ///< Declared series position, preserved as text.
  std::string language;                        ///< Declared language, without normalization.
  std::string format;                          ///< Recognized format or extension hint.
  std::vector<MetadataIdentifier> identifiers; ///< Declared identifiers, without deduplication.
  bool embedded{};                             ///< At least one nonempty embedded field was read.
  std::string diagnostic;                      ///< Missing, malformed or limited metadata explanation.
};

/** @brief Per-call hard admission limits; bytes refer to encoded source/member bytes. */
struct MetadataLimits {
  std::size_t maxMetadataBytes{2 * 1024 * 1024}; ///< Total decompressed metadata bytes retained/parsed.
  std::size_t maxReadBytes{16 * 1024 * 1024};    ///< Total file bytes read, including repeated ZIP reads.
  std::size_t maxZipEntries{65536};              ///< Maximum central directory entries inspected.
  std::size_t maxTextBytes{4096};                ///< Maximum UTF-8 bytes in each returned text field.
  std::size_t maxAuthors{32};                    ///< Maximum nonempty embedded author entries.
  std::size_t maxIdentifiers{32};                ///< Maximum nonempty embedded identifier entries.
  std::size_t maxRetainedBytes{64 * 1024};       ///< Total bytes in returned strings, excluding container overhead.
};

/** @brief Read bibliographic hints without loading document bodies, images or renderers.
 * @param path Existing regular file; native Unicode paths are supported.
 * @param limits Per-call allocation/read/field limits. Zero limits admit no corresponding data.
 * @param stop Cancellation token, checked during reads, ZIP callbacks and metadata traversal.
 * @return Owning metadata; malformed/unsupported/limited metadata uses filename fallback and a diagnostic.
 * Throws ReaderError(IO_ERROR) for inaccessible/nonregular files, I/O failures or cancellation;
 * allocation failure propagates. Cancellation text is "Metadata read cancelled".
 * Calls share no mutable state and may run concurrently. No files are modified. ZIP64 metadata
 * is currently unsupported. FB2 body/ZIP member CRC after its description is not validated.
 * FB2 description admission also bounds XML nesting to 64 and markup nodes to 20000 before DOM parsing.
 * Count/retained-byte limit violations discard all embedded fields. Diagnostics are at most
 * 4096 UTF-8 bytes and also fit maxRetainedBytes; very small limits may omit fallback text.
 */
BookMetadata readBookMetadata(const std::filesystem::path &path, const MetadataLimits &limits = {},
                              std::stop_token stop = {});

/** @brief Check the library's supported book suffixes, excluding standalone raster images.
 * @param path Candidate file; directories, missing paths and inaccessible paths return false.
 * @return True for a regular file with a supported book/container suffix, without opening it.
 */
bool isLibraryBookPath(const std::filesystem::path &path);
} // namespace reader
