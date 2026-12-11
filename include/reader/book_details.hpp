// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

/** @file
 * @brief Explicit bounded local-book details extraction without changing the book.
 */
#pragma once

#include "book_metadata.hpp"
#include "document.hpp"
#include <optional>

namespace reader {
/** @brief Independently owned optional details and bibliographic metadata. */
struct BookDetails {
  BookMetadata metadata;         ///< Existing bibliographic hints and fallback.
  std::string description;       ///< Sanitized UTF-8 text with paragraph breaks.
  std::optional<Resource> cover; ///< Encoded image; caller chooses whether to decode.
  std::string diagnostic;        ///< Optional extraction failure; metadata remains usable.
};

/** @brief Per-call admission limits, independent of the catalogue scanner. */
struct BookDetailsLimits {
  MetadataLimits metadata{};                  ///< Existing metadata limits.
  std::size_t maxDescriptionBytes{16 * 1024}; ///< Maximum output UTF-8 description bytes.
  std::size_t maxCoverBytes{4 * 1024 * 1024}; ///< Maximum encoded cover bytes.
  std::size_t maxReadBytes{32 * 1024 * 1024}; ///< Total file bytes read and decompressed FB2 scan bound.
};

/** @brief Read local details without loading document bodies or writing files.
 * @param path Existing regular local file, including native Unicode paths.
 * @param limits Per-operation read, metadata, description and encoded-image bounds.
 * @param stop Cooperative cancellation; checked during reading and extraction.
 * @return Owning metadata and optional details. FB2/FB2.ZIP and EPUB supply description and cover
 * when present and supported. Other formats retain metadata and an explanatory diagnostic.
 * Malformed or unavailable optional content leaves the metadata and any already extracted text intact.
 * Throws ReaderError(IO_ERROR) for inaccessible files, I/O failure or cancellation; allocation failure
 * propagates. No directory traversal, book mutation, network activity or image decoding occurs.
 * Metadata and details use one cumulative file-read budget. ZIP64 and encrypted ZIP remain unsupported.
 */
BookDetails readBookDetails(const std::filesystem::path &path, const BookDetailsLimits &limits = {},
                            std::stop_token stop = {});
} // namespace reader
