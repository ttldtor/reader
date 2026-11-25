// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "office_package.hpp"
#include "xhtml.hpp"

#include <algorithm>
#include <unordered_map>

namespace reader::formats {
OfficeXml::OfficeXml(std::span<const std::uint8_t> bytes, const Limits &limits) {
  decoded = parseXmlContent(document, bytes, limits, namespaces);
}

bool OfficeXml::is(pugi::xml_node node, std::string_view uri, std::string_view name) const {
  return node.type() == pugi::node_element && qualifiedLocalName(node.name()) == name &&
         namespaces.resolve(node, node.name()) == uri;
}

std::string_view OfficeXml::attribute(pugi::xml_node node, std::string_view uri, std::string_view name) const {
  for (const auto attribute : node.attributes()) {
    if (qualifiedLocalName(attribute.name()) == name && namespaces.resolve(node, attribute.name(), true) == uri)
      return attribute.value();
  }

  return {};
}

pugi::xml_node OfficeXml::child(pugi::xml_node node, std::string_view uri, std::string_view name) const {
  for (const auto candidate : node.children()) {
    if (is(candidate, uri, name))
      return candidate;
  }

  return {};
}

std::size_t OfficeXml::decodedBytes() const noexcept {
  return decoded;
}

OfficePackage::OfficePackage(Bytes bytes, const Limits &limits) : limits(limits), archive(std::move(bytes), limits) {
  requireSize(archive.size(), limits.maxBlocks, "Office package members");
}

bool OfficePackage::contains(std::string_view part) const {
  return archive.contains(part);
}

void OfficePackage::expectMimeType(std::string_view expected) {
  if (sealed)
    throw std::logic_error("Office media type cannot be loaded after resource admission");

  constexpr std::string_view PART = "mimetype";
  const auto old = textParts.find(std::string(PART));
  const auto previous = old == textParts.end() ? 0 : old->second;

  if (old == textParts.end())
    requireSize(textParts.size() + 1, limits.maxBlocks, "Office text parts");

  const auto available = limits.maxExpandedBytes - (textBytes - previous);
  const auto bytes = archive.read(PART, std::min(expected.size(), available));
  const std::string_view actual(reinterpret_cast<const char *>(bytes.data()), bytes.size());

  if (actual != expected)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Unexpected Office package media type");

  textParts.insert_or_assign(std::string(PART), bytes.size());
  textBytes = textBytes - previous + bytes.size();
}

std::unique_ptr<OfficeXml> OfficePackage::readXml(std::string_view part) {
  if (sealed)
    throw std::logic_error("Office XML cannot be loaded after final resource admission");

  const auto old = textParts.find(std::string(part));
  const auto previous = old == textParts.end() ? 0 : old->second;

  if (old == textParts.end())
    requireSize(textParts.size() + 1, limits.maxBlocks, "Office XML parts");

  const auto available = limits.maxExpandedBytes - (textBytes - previous);
  const auto bytes = archive.read(part, available);
  auto partLimits = limits;

  partLimits.maxExpandedBytes = available;

  auto xml = std::make_unique<OfficeXml>(bytes, partLimits);
  const auto size = std::max(bytes.size(), xml->decodedBytes());

  requireSize(size, available, "Expanded Office XML content");
  textBytes = textBytes - previous + size;
  textParts.insert_or_assign(std::string(part), size);

  return xml;
}

std::string OfficePackage::resolve(std::string_view basePart, std::string_view uri) const {
  if (uri.starts_with("//"))
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "An Office part cannot name an external resource");

  if (uri.starts_with('/')) {
    uri.remove_prefix(1);

    return resolvePath({}, uri);
  }

  return resolvePath(basePart, uri);
}

void OfficePackage::finish(Document &document) {
  if (sealed)
    throw std::logic_error("Office resources can only be admitted once");

  sealed = true;

  struct Image {
    std::string part;
    std::string key;
    std::string media;
  };

  std::vector<Image> pending;
  std::unordered_map<std::string, std::string> loaded;

  for (auto &block : document.blocks) {
    auto *image = std::get_if<ImageBlock>(&block);

    if (!image)
      continue;

    if (!image->resource.empty() && !archive.contains(image->resource))
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Office image part is missing: " + image->resource);

    const auto media = inferMediaType(image->resource);

    if (image->resource.empty() || media == "image/svg+xml" || media == "application/octet-stream") {
      Paragraph alternative;
      Span span;

      span.text = image->alternative;
      alternative.spans.push_back(std::move(span));
      block = std::move(alternative);

      continue;
    }

    if (const auto found = loaded.find(image->resource); found != loaded.end()) {
      image->resource = found->second;

      continue;
    }

    const auto key = "reader:office-image:" + std::to_string(loaded.size());

    pending.push_back({image->resource, key, media});
    loaded.emplace(image->resource, key);
    image->resource = key;
  }

  const auto content = std::max(textBytes, documentTextBytes(document, limits.maxExpandedBytes));
  std::size_t used = content;

  requireSize(content, limits.maxExpandedBytes, "Office content");

  // Every final block/string/identifier is admitted before the first payload.
  for (const auto &image : pending) {
    const auto cap = std::min(limits.maxImageBytes, limits.maxExpandedBytes - used);
    auto bytes = archive.read(image.part, cap);

    used += bytes.size();
    document.resources.emplace(image.key, Resource{std::move(bytes), image.media});
  }
}

Document loadOfficeBook(Bytes bytes, BookFormat format, const Limits &limits) {
  requireSize(bytes.size(), limits.maxFileBytes, "Office package input");

  OfficePackage package(std::move(bytes), limits);
  Document document;

  if (format == BookFormat::DOCX)
    document = loadDocx(package, limits);
  else if (format == BookFormat::ODT)
    document = loadOdt(package, limits);
  else
    throw ReaderError(ErrorCode::UNSUPPORTED_FORMAT, "Unsupported Office book format");

  package.finish(document);

  return document;
}
} // namespace reader::formats
