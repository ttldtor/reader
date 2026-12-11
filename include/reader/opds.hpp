// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
/** @file
 * @brief Bounded OPDS 1.2 Atom and OpenSearch parsing without I/O.
 */
#pragma once

#include "reader/book_metadata.hpp"
#include <string_view>

namespace reader {
/** @brief Bounded OPDS parser admission limits, measured in UTF-8 bytes and XML nodes. */
struct OpdsLimits {
  std::size_t maxInputBytes{2 * 1024 * 1024}; ///< Maximum encoded document bytes.
  std::size_t maxDepth{64};                   ///< Maximum XML nesting depth.
  std::size_t maxNodes{20000};                ///< Maximum XML nodes including text.
  std::size_t maxEntries{200};                ///< Maximum entries in a feed.
  std::size_t maxLinks{32};                   ///< Maximum links in a feed or entry.
  std::size_t maxAuthors{32};                 ///< Maximum authors and identifiers per entry.
  std::size_t maxFieldBytes{4096};            ///< Maximum bytes in each retained field.
  std::size_t maxRetainedBytes{512 * 1024};   ///< Maximum bytes retained by one parse.
  std::size_t maxDescriptionBytes{16 * 1024}; ///< Maximum plain bytes, and source bytes for escaped HTML.
};

/** @brief An owning, resolved HTTP(S) link advertised by an OPDS feed. */
struct OpdsLink {
  std::string url;   ///< Absolute resolved URI or an unexpanded search URI template.
  std::string type;  ///< Advertised media type, without inferred trust.
  std::string title; ///< Optional link title.
  std::string rel;   ///< Space-separated relation tokens.
  bool indirect{};   ///< The link advertises an indirect acquisition chain.
};

/** @brief One navigation or publication entry. */
struct OpdsEntry {
  /** @brief Empty entry; checked-container construction may allocate. */
  OpdsEntry() = default;
  /** @param other Entry whose data is copied into independent storage. */
  OpdsEntry(const OpdsEntry &other) = default;
  /** @param other Entry to copy. @return This entry. */
  OpdsEntry &operator=(const OpdsEntry &other) = default;

  /** @param other Entry whose data is exchanged after empty container construction. */
  OpdsEntry(OpdsEntry &&other) {
    *this = std::move(other);
  }

  /** @param other Entry to exchange with. @return This entry. */
  OpdsEntry &operator=(OpdsEntry &&other) noexcept {
    id.swap(other.id);
    metadata = std::move(other.metadata);
    description.swap(other.description);
    links.swap(other.links);
    return *this;
  }

  std::string id;              ///< Atom identity; no automatic equivalence with another catalogue.
  BookMetadata metadata;       ///< Owning bibliographic hints.
  std::string description;     ///< Plain summary or inline content, bounded by maxDescriptionBytes.
  std::vector<OpdsLink> links; ///< Advertised links, retained in source order.
};

/** @brief An owning OPDS 1.2 feed or a single Atom entry document. */
struct OpdsFeed {
  /** @brief Empty feed; checked-container construction may allocate. */
  OpdsFeed() = default;
  /** @param other Feed whose data is copied into independent storage. */
  OpdsFeed(const OpdsFeed &other) = default;
  /** @param other Feed to copy. @return This feed. */
  OpdsFeed &operator=(const OpdsFeed &other) = default;

  /** @param other Feed whose data is exchanged after empty container construction. */
  OpdsFeed(OpdsFeed &&other) {
    *this = std::move(other);
  }

  /** @param other Feed to exchange with. @return This feed. */
  OpdsFeed &operator=(OpdsFeed &&other) noexcept {
    url.swap(other.url);
    title.swap(other.title);
    entries.swap(other.entries);
    links.swap(other.links);
    return *this;
  }

  std::string url;                ///< Effective document URL after redirects.
  std::string title;              ///< Feed title, if supplied.
  std::vector<OpdsEntry> entries; ///< Feed entries, in source order.
  std::vector<OpdsLink> links;    ///< Feed navigation and search links.
};

/** @param xml UTF-8 Atom XML, containing an OPDS feed or one Atom entry.
 * @param effectiveUrl Absolute HTTP(S) document URL, used as the initial XML base.
 * @param limits Finite input, tree and retained-data bounds.
 * @return Owning parsed feed. Throws ReaderError on malformed, unsupported or over-limit input;
 * no network or filesystem I/O is performed. DTDs and external entities are rejected.
 * A nonempty Atom summary takes precedence over inline text/html/xhtml content. External content
 * and unsupported content types are ignored; HTML scripts and styles are omitted.
 */
OpdsFeed parseOpdsFeed(std::string_view xml, std::string_view effectiveUrl, const OpdsLimits &limits = {});

/** @param xml UTF-8 OpenSearch description XML.
 * @param effectiveUrl Absolute HTTP(S) document URL, used as the initial XML base.
 * @param limits Finite input, tree and retained-data bounds.
 * @return Owning URI template for an Atom results feed. Throws ReaderError on invalid input.
 */
std::string parseOpdsSearch(std::string_view xml, std::string_view effectiveUrl, const OpdsLimits &limits = {});

/** @param uriTemplate OpenSearch URI template, already resolved against its XML base.
 * @param terms UTF-8 search text, encoded as one query parameter value.
 * @return Absolute HTTP(S) URL. Unsupported required placeholders fail with ReaderError.
 */
std::string expandOpdsSearch(std::string_view uriTemplate, std::string_view terms);

/** @param mediaType Declared media type, including optional parameters.
 * @return Supported filename extension including '.', or an empty string for unsupported formats.
 */
std::string opdsFormatExtension(std::string_view mediaType);

/** @param link Advertised link.
 * @return True only for direct acquisition or open-access relation and a supported media type.
 */
bool isOpdsAcquisition(const OpdsLink &link);
} // namespace reader
