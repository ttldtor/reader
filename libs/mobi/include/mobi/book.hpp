// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace mobi {
/** @brief Text/container family selected after inspecting the MOBI headers. */
enum class Format {
  MOBI6,
  KF8
};

/** @brief Stable parser failure categories; allocation failure remains std::bad_alloc. */
enum class ErrorCode {
  INVALID_DATA,
  UNSUPPORTED_FORMAT,
  UNSUPPORTED_ENCRYPTION,
  LIMIT_EXCEEDED
};

/** @brief Owning parser diagnostic, independent of any application error type. */
class Error : public std::runtime_error {
public:
  /** @param code Stable failure category. @param message Owning diagnostic text. */
  Error(ErrorCode code, std::string message) : std::runtime_error(std::move(message)), code_(code) {
  }

  /** @return The failure category, valid for this error object's lifetime. */
  ErrorCode code() const noexcept {
    return code_;
  }

private:
  ErrorCode code_;
};

/** @brief Positive parser limits; these bound charged content/work, not total process RSS. */
struct Limits {
  std::size_t maxInputBytes{64 * 1024 * 1024};     ///< Largest accepted memory-buffer input.
  std::size_t maxExpandedBytes{128 * 1024 * 1024}; ///< Aggregate charged expanded/parser-result bytes.
  std::size_t maxResourceBytes{16 * 1024 * 1024};  ///< Largest retained encoded resource.
  std::size_t maxMetadataBytes{16 * 1024 * 1024};  ///< Aggregate metadata/index storage charge.
  std::size_t maxRecords{65535};                   ///< Maximum PalmDB record count, limited by its 16-bit field.
  std::size_t maxResources{100000};                ///< Maximum retained resource descriptors.
  std::size_t maxSections{100000};                 ///< Maximum reconstructed content sections.
  std::size_t maxIndexEntries{500000};             ///< Maximum aggregate parsed index entries.
  std::size_t maxRecursionDepth{64};               ///< Maximum dictionary/navigation recursion depth.
  std::size_t maxWorkUnits{512 * 1024 * 1024};     ///< Aggregate parser/decompressor work charge.
};

/** @brief Owning UTF-8 book metadata. Missing optional properties are empty. */
struct Metadata {
  std::string title;                ///< Authored title or an empty string.
  std::vector<std::string> authors; ///< Ordered author names, when present.
  std::string language;             ///< Language identifier, when available.
  std::string identifier;           ///< Container/document identifier, when available.
};

/** @brief Owning encoded resource; no image or font decoder is part of the core. */
struct Resource {
  std::string id;                  ///< Normalized book-relative resource path, unique within the result.
  std::string mediaType;           ///< Detected media type, or application/octet-stream.
  std::vector<std::uint8_t> bytes; ///< Owning encoded resource bytes.
};

/** @brief Owning UTF-8 HTML section, before application layout or CSS processing. */
struct Section {
  std::string id;   ///< Unique book-relative section path used by internal navigation.
  std::string html; ///< Reconstructed markup with normalized internal resource/link references.
};

/** @brief One flattened navigation item with an explicit nesting depth. */
struct NavigationEntry {
  std::string label;  ///< Owning UTF-8 caption.
  std::string target; ///< Canonical section path and optional fragment identifier.
  unsigned depth{};   ///< Zero-based nesting depth, bounded by Limits.
};

/** @brief Fully owning parser result; independent copies may be used by independent callers. */
struct Book {
  Format format{Format::MOBI6};            ///< Selected content family.
  bool hybrid{};                           ///< Whether KF8 was selected from a combined MOBI6/KF8 input.
  Metadata metadata;                       ///< Owning decoded metadata.
  std::vector<Section> sections;           ///< Reconstructed reading-order sections.
  std::vector<Resource> resources;         ///< Owning encoded resources referenced by the book.
  std::vector<NavigationEntry> navigation; ///< Authored navigation where recoverable.
};

/** @brief Parse one bounded, unencrypted MOBI/AZW/AZW3 memory buffer.
 * @param input Borrowed bytes, required to remain alive only until this call returns.
 * @param limits Positive resource, recursion and work limits.
 * @return Fully owning metadata, sections, resources and navigation. No result borrows input.
 * @throws Error For invalid, unsupported, encrypted or excessive input.
 * Allocation failure remains std::bad_alloc. No file, network, process, UI or terminal I/O occurs.
 * Calls share no mutable parser state and may run concurrently with independent input/results.
 * This experimental source API does not promise a stable ABI or browser-level CSS rendering.
 */
Book parse(std::span<const std::uint8_t> input, Limits limits = {});
} // namespace mobi
