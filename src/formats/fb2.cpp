// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"

#include <algorithm>
#include <array>

namespace reader::formats {
namespace {
Bytes decodeBase64(pugi::xml_node binary, const Limits &limits) {
  std::vector<std::string_view> chunks;
  std::size_t characters{};

  for (const auto node : binary.children()) {
    if (node.type() != pugi::node_pcdata && node.type() != pugi::node_cdata) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "FB2 binary must contain base64 text only");
    }

    chunks.emplace_back(node.value());

    for (const unsigned char ch : chunks.back()) {
      if (ch != ' ' && ch != '\r' && ch != '\n' && ch != '\t')
        ++characters;
    }
  }

  if (characters % 4 != 0)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid FB2 base64 length");

  const auto maximumBytes = characters / 4 * 3;

  // At most two padding bytes can be removed from a complete base64 quartet.
  if (maximumBytes > limits.maxImageBytes && maximumBytes - limits.maxImageBytes > 2) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "FB2 image exceeds the configured limit");
  }

  Bytes result;
  std::array<unsigned, 4> quartet{};
  std::size_t count{};
  bool ended{};

  result.reserve(std::min(maximumBytes, limits.maxImageBytes));

  for (const auto encoded : chunks) {
    for (const unsigned char ch : encoded) {
      if (ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t')
        continue;
      if (ended)
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Data follows FB2 base64 padding");

      unsigned value{};

      if (ch >= 'A' && ch <= 'Z')
        value = ch - 'A';
      else if (ch >= 'a' && ch <= 'z')
        value = ch - 'a' + 26;
      else if (ch >= '0' && ch <= '9')
        value = ch - '0' + 52;
      else if (ch == '+')
        value = 62;
      else if (ch == '/')
        value = 63;
      else if (ch == '=')
        value = 64;
      else
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid character in FB2 base64");

      quartet[count++] = value;

      if (count != 4)
        continue;
      if (quartet[0] == 64 || quartet[1] == 64 || (quartet[2] == 64 && quartet[3] != 64)) {
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid FB2 base64 padding");
      }

      const auto bytes = quartet[2] == 64 ? 1U : quartet[3] == 64 ? 2U : 3U;

      requireSize(bytes, limits.maxImageBytes - result.size(), "FB2 image");
      result.push_back(static_cast<std::uint8_t>((quartet[0] << 2) | (quartet[1] >> 4)));

      if (bytes > 1)
        result.push_back(static_cast<std::uint8_t>((quartet[1] << 4) | (quartet[2] >> 2)));
      if (bytes > 2)
        result.push_back(static_cast<std::uint8_t>((quartet[2] << 6) | quartet[3]));

      ended = bytes != 3;
      count = 0;
    }
  }

  return result;
}

// Cover metadata is optional: broken/external references must not hide a valid body.
void prependCover(Document &document, pugi::xml_node metadata, std::size_t mainBodyBlocks, const Limits &limits) {
  std::string resource;

  for (auto image : child(metadata, "coverpage").children()) {
    if (localName(image.name()) != "image")
      continue;

    for (auto attribute : image.attributes()) {
      const std::string_view uri = attribute.value();

      if (localName(attribute.name()) == "href" && uri.starts_with('#') && uri.size() > 1 &&
          document.resources.contains(std::string(uri.substr(1)))) {
        resource = uri.substr(1);

        break;
      }
    }

    if (!resource.empty())
      break;
  }

  if (resource.empty())
    return;

  const bool inBody =
    std::any_of(document.blocks.begin(), document.blocks.begin() + mainBodyBlocks, [&](const Block &block) {
      const auto *image = std::get_if<ImageBlock>(&block);

      return image && image->resource == resource;
    });

  if (inBody)
    return;

  if (document.blocks.size() >= limits.maxBlocks)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Document blocks exceed the configured limit");

  document.blocks.insert(document.blocks.begin(), ImageBlock{std::move(resource), "Cover"});

  // All existing anchors, including notes, still name the same authored block.
  for (auto &[target, index] : document.anchors)
    ++index;

  for (auto &index : document.legacyBlockIndices)
    ++index;
}
} // namespace

Document loadFb2(std::span<const std::uint8_t> bytes, const Limits &limits) {
  requireSize(bytes.size(), limits.maxExpandedBytes, "FB2 content");

  pugi::xml_document xml;

  // CODE may contain whitespace-only nodes between links or emphasis spans.
  // Ordinary paragraphs still normalize whitespace in BlockWriter.
  parseXml(xml, bytes, pugi::parse_default | pugi::parse_ws_pcdata);

  const auto root = xml.document_element();

  if (localName(root.name()) != "FictionBook")
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "FB2 root must be FictionBook");

  Document document;

  document.blockLayoutVersion = FB2_BLOCK_LAYOUT_VERSION;

  const auto metadata = child(child(root, "description"), "title-info");

  document.title = nodeText(child(metadata, "book-title"));
  document.language = declaredNaturalLanguage(child(metadata, "lang").child_value());

  const auto author = child(metadata, "author");

  for (const auto part : {"first-name", "middle-name", "last-name"}) {
    const auto value = nodeText(child(author, part));

    if (!value.empty()) {
      if (!document.author.empty())
        document.author += ' ';
      document.author += value;
    }
  }

  std::size_t expandedBytes{bytes.size()};

  for (auto binary : root.children()) {
    if (localName(binary.name()) != "binary")
      continue;

    const std::string id = binary.attribute("id").value();

    if (id.empty() || document.resources.contains(id))
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "FB2 binary id is empty or duplicated");

    auto resourceLimits = limits;

    resourceLimits.maxImageBytes = std::min(limits.maxImageBytes, limits.maxExpandedBytes - expandedBytes);

    auto data = decodeBase64(binary, resourceLimits);

    expandedBytes += data.size();
    document.resources.emplace(id, Resource{std::move(data), binary.attribute("content-type").value()});
  }

  pugi::xml_node mainBody;

  for (auto body : root.children()) {
    const std::string_view name = body.attribute("name").value();

    if (localName(body.name()) == "body" && (name.empty() || name == "main")) {
      mainBody = body;

      break;
    }
  }

  if (!mainBody)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "FB2 has no main body");

  BlockWriter writer(document, limits);

  writer.recordLegacyBlocks();

  const auto resolve = [&](std::string_view uri) {
    if (uri.empty() || uri.front() != '#')
      throw ReaderError(ErrorCode::INVALID_IMAGE, "FB2 image must reference an embedded binary");

    std::string id(uri.substr(1));

    if (!document.resources.contains(id))
      throw ReaderError(ErrorCode::INVALID_IMAGE, "FB2 image references a missing binary: " + id);

    return id;
  };

  appendXml(mainBody, writer, resolve, {}, 0, 0, 0, true, true);
  writer.flush();

  const auto mainBodyBlocks = document.blocks.size();

  // Keep note targets owned and reachable after the complete main reading stream.
  for (auto body : root.children()) {
    if (localName(body.name()) == "body" && std::string_view(body.attribute("name").value()) == "notes") {
      appendXml(body, writer, resolve, {}, 0, 0, 0, false, true);
      writer.flush();
    }
  }

  prependCover(document, metadata, mainBodyBlocks, limits);
  retainResolvedContents(document);

  return document;
}
} // namespace reader::formats
