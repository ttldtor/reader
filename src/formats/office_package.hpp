// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include "markup_node.hpp"
#include "zip_archive.hpp"

#include <memory>

namespace reader::formats {
/** @brief Stable owner of a prepared XML part and its namespace bindings.
 * Nodes and attribute views borrow this object; do not mutate the prepared DOM.
 * The owner may outlive its ZIP package. Copy/move are disabled to keep bindings stable.
 */
class OfficeXml {
public:
  /** @param bytes Encoded XML borrowed synchronously and copied into the DOM.
   * @param limits Decoded-content/depth bounds; parser allocations are not an RSS cap.
   */
  OfficeXml(std::span<const std::uint8_t> bytes, const Limits &limits);
  OfficeXml(const OfficeXml &) = delete;
  OfficeXml &operator=(const OfficeXml &) = delete;

  bool is(pugi::xml_node node, std::string_view uri, std::string_view name) const;
  std::string_view attribute(pugi::xml_node node, std::string_view uri, std::string_view name) const;
  pugi::xml_node child(pugi::xml_node node, std::string_view uri, std::string_view name) const;
  std::size_t decodedBytes() const noexcept;

  pugi::xml_document document; ///< Prepared owning tree; mutate neither nodes nor attributes.

private:
  XmlNamespaces namespaces;
  std::size_t decoded{};
};

/** @brief Owns one immutable ZIP input and aggregate XML/resource admission.
 * Used synchronously for one load; all XML must be read before finish reads raster payloads.
 */
class OfficePackage {
public:
  OfficePackage(Bytes bytes, const Limits &limits);
  bool contains(std::string_view part) const;
  /** @param expected Exact UTF-8 package media type required in the mimetype member.
   * Admits its bytes once; throws for missing, mismatched or oversized content.
   * Must precede finish(); no external data is fetched.
   */
  void expectMimeType(std::string_view expected);
  /** @param part Literal canonical member name, not a URI.
   * @return Stable owning XML part; repeated reads count the source once.
   * Throws ReaderError for missing/invalid/oversized content; never fetches external data.
   */
  std::unique_ptr<OfficeXml> readXml(std::string_view part);
  /** @param basePart Canonical owner member used for relative relationships.
   * @param uri Package-relative or package-absolute URI; root escape is rejected.
   * @return Owning canonical literal member name; no I/O occurs.
   */
  std::string resolve(std::string_view basePart, std::string_view uri) const;
  /** @param document Owning text/model with deferred canonical image part names.
   * Resolves final identifiers before payload reads, then owns each distinct raster once.
   * One-shot: on failure no complete Document is published by the enclosing loader.
   */
  void finish(Document &document);

private:
  Limits limits;
  ZipArchive archive;
  std::unordered_map<std::string, std::size_t> textParts;
  std::size_t textBytes{};
  bool sealed{};
};

Document loadDocx(OfficePackage &package, const Limits &limits);
Document loadOdt(OfficePackage &package, const Limits &limits);
Document loadOfficeBook(Bytes bytes, BookFormat format, const Limits &limits);
} // namespace reader::formats
