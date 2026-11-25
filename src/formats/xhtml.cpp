// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "xhtml.hpp"
#include "markup_node.hpp"

#include "xhtml_entities.h"

#include <algorithm>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace reader::formats {
namespace {
constexpr unsigned MAX_XHTML_NESTING = 256;
constexpr std::uint32_t MAX_UNICODE_SCALAR = 0x10ffff;

[[noreturn]] void invalidXhtml(std::string_view message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string(message));
}

struct DecodeBudget {
  std::size_t used{};
  std::size_t maximum{};

  void charge(std::size_t count) {
    if (count > maximum - used) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Decoded XHTML exceeds the expanded-content limit");
    }

    used += count;
  }
};

void validateEncodedCharacters(std::span<const std::uint8_t> bytes, pugi::xml_encoding encoding) {
  std::size_t unit = 1;

  switch (encoding) {
  case pugi::encoding_utf16_le:
  case pugi::encoding_utf16_be:
  case pugi::encoding_utf16:
    unit = 2;

    break;
  case pugi::encoding_utf32_le:
  case pugi::encoding_utf32_be:
  case pugi::encoding_utf32:
    unit = 4;

    break;
  case pugi::encoding_wchar:
    unit = sizeof(wchar_t);

    break;
  default:
    break;
  }

  if (bytes.size() % unit != 0) {
    invalidXhtml("Truncated encoded XHTML code unit");
  }

  for (std::size_t offset = 0; offset < bytes.size(); offset += unit) {
    const auto character = bytes.subspan(offset, unit);

    if (std::ranges::all_of(character, [](std::uint8_t value) {
          return value == 0;
        })) {
      invalidXhtml("XHTML source contains a forbidden NUL character");
    }
  }
}

void appendDecoded(std::string &destination, std::string_view value, DecodeBudget &budget) {
  budget.charge(value.size());
  destination.append(value);
}

bool xmlScalar(std::uint32_t value) {
  return value == 0x9 || value == 0xa || value == 0xd || (value >= 0x20 && value <= 0xd7ff) ||
         (value >= 0xe000 && value <= 0xfffd) || (value >= 0x10000 && value <= MAX_UNICODE_SCALAR);
}

void appendScalar(std::string &destination, std::uint32_t value, DecodeBudget &budget) {
  if (!xmlScalar(value)) {
    invalidXhtml("Invalid XML numeric character reference");
  }

  char bytes[4];
  std::size_t length{};

  if (value < 0x80) {
    bytes[length++] = static_cast<char>(value);
  } else if (value < 0x800) {
    bytes[length++] = static_cast<char>(0xc0 | (value >> 6));
    bytes[length++] = static_cast<char>(0x80 | (value & 0x3f));
  } else if (value < 0x10000) {
    bytes[length++] = static_cast<char>(0xe0 | (value >> 12));
    bytes[length++] = static_cast<char>(0x80 | ((value >> 6) & 0x3f));
    bytes[length++] = static_cast<char>(0x80 | (value & 0x3f));
  } else {
    bytes[length++] = static_cast<char>(0xf0 | (value >> 18));
    bytes[length++] = static_cast<char>(0x80 | ((value >> 12) & 0x3f));
    bytes[length++] = static_cast<char>(0x80 | ((value >> 6) & 0x3f));
    bytes[length++] = static_cast<char>(0x80 | (value & 0x3f));
  }

  appendDecoded(destination, {bytes, length}, budget);
}

void appendReference(std::string &destination, std::string_view reference, DecodeBudget &budget) {
  if (reference.starts_with('#')) {
    reference.remove_prefix(1);
    const unsigned radix = reference.starts_with('x') ? 16 : 10;

    if (radix == 16) {
      reference.remove_prefix(1);
    }

    if (reference.empty()) {
      invalidXhtml("Empty XML numeric character reference");
    }

    std::uint32_t value{};

    for (const auto ch : reference) {
      const auto digit = ch >= '0' && ch <= '9'   ? ch - '0'
                         : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                         : ch >= 'A' && ch <= 'F' ? ch - 'A' + 10
                                                  : -1;

      if (digit < 0 || static_cast<unsigned>(digit) >= radix ||
          value > (MAX_UNICODE_SCALAR - static_cast<unsigned>(digit)) / radix) {
        invalidXhtml("Invalid or overflowing XML numeric character reference");
      }

      value = value * radix + static_cast<unsigned>(digit);
    }

    appendScalar(destination, value, budget);

    return;
  }

  // Reuse the pinned HTML reference data instead of maintaining another mapping.
  // XML requires the terminal semicolon; legacy HTML's partial-name recovery
  // does not apply. The caller decodes each original value exactly once.
  std::size_t length{};
  const auto *value = readerXhtmlEntity(reference.data(), reference.size(), &length);

  if (!value) {
    invalidXhtml("Unsupported XHTML entity reference; custom DTD entities are not expanded");
  }

  appendDecoded(destination, {value, length}, budget);
}

std::string decodeReferences(std::string_view source, DecodeBudget &budget) {
  std::string result;
  std::size_t offset{};

  while (offset < source.size()) {
    const auto ampersand = source.find('&', offset);

    if (ampersand == std::string_view::npos) {
      appendDecoded(result, source.substr(offset), budget);

      break;
    }

    appendDecoded(result, source.substr(offset, ampersand - offset), budget);

    const auto semicolon = source.find(';', ampersand + 1);

    if (semicolon == std::string_view::npos) {
      invalidXhtml("Unterminated XHTML character reference");
    }

    appendReference(result, source.substr(ampersand + 1, semicolon - ampersand - 1), budget);
    offset = semicolon + 1;
  }

  return result;
}

void decodeNodeValue(pugi::xml_node node, DecodeBudget &budget) {
  const std::string_view value(node.value());

  if (node.type() == pugi::node_cdata || value.find('&') == std::string_view::npos) {
    budget.charge(value.size());

    return;
  }

  const auto decoded = decodeReferences(value, budget);

  if (!node.set_value(decoded.c_str())) {
    throw std::bad_alloc{};
  }
}

void decodeAttributes(pugi::xml_node node, DecodeBudget &budget) {
  for (auto attribute : node.attributes()) {
    const std::string_view value(attribute.value());

    if (value.find('&') == std::string_view::npos) {
      budget.charge(value.size());

      continue;
    }

    const auto decoded = decodeReferences(value, budget);

    if (!attribute.set_value(decoded.c_str())) {
      throw std::bad_alloc{};
    }
  }
}

void validateNamespaces(pugi::xml_node node, const XmlNamespaces &namespaces) {
  const std::string_view name(node.name());

  if (name.starts_with("xmlns:")) {
    invalidXhtml("The xmlns prefix cannot name an XHTML element");
  }

  (void)namespaces.resolve(node, name);
  std::set<std::pair<std::string_view, std::string_view>> attributes;

  for (auto attribute : node.attributes()) {
    const std::string_view key(attribute.name());
    const std::string_view value(attribute.value());
    const bool declaration = key == "xmlns" || key.starts_with("xmlns:");

    if (declaration) {
      const auto prefix = key == "xmlns" ? std::string_view{} : key.substr(6);

      if ((key != "xmlns" && (prefix.empty() || prefix.find(':') != std::string_view::npos)) || prefix == "xmlns" ||
          value == XMLNS_NAMESPACE || (prefix == "xml" && value != XML_NAMESPACE) ||
          (prefix != "xml" && value == XML_NAMESPACE) || (!prefix.empty() && value.empty())) {
        invalidXhtml("Invalid XHTML namespace declaration");
      }
    }

    const auto uri = namespaces.resolve(node, key, true);

    if (!attributes.emplace(uri, qualifiedLocalName(key)).second) {
      invalidXhtml("Duplicate XHTML attribute expanded name");
    }
  }
}

void prepareTree(pugi::xml_node node, DecodeBudget &budget, XmlNamespaces &namespaces, unsigned depth) {
  requireSize(depth, MAX_XHTML_NESTING, "XHTML nesting");

  if (node.type() == pugi::node_pcdata || node.type() == pugi::node_cdata) {
    decodeNodeValue(node, budget);

    return;
  }

  if (node.type() == pugi::node_element) {
    // Decode all declarations before resolving names on this same element.
    decodeAttributes(node, budget);
    namespaces.observe(node);
    validateNamespaces(node, namespaces);
  }

  for (auto child : node.children()) {
    prepareTree(child, budget, namespaces, depth + 1);
  }
}
} // namespace

std::size_t parseXmlContent(pugi::xml_document &document, std::span<const std::uint8_t> bytes, const Limits &limits,
                            XmlNamespaces &namespaces) {
  requireSize(bytes.size(), limits.maxExpandedBytes, "XML source");

  // Preserve whitespace-only source nodes, especially between inline elements
  // and inside PRE. Decode references ourselves once; CDATA remains literal.
  constexpr unsigned FLAGS = (pugi::parse_default | pugi::parse_ws_pcdata | pugi::parse_doctype) & ~pugi::parse_escapes;

  const auto parsed = document.load_buffer(bytes.data(), bytes.size(), FLAGS);

  if (!parsed) {
    if (parsed.status == pugi::status_out_of_memory) {
      throw std::bad_alloc{};
    }

    throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string("Invalid XML content: ") + parsed.description());
  }

  validateEncodedCharacters(bytes, parsed.encoding);

  std::size_t roots{};

  for (auto node : document.children()) {
    if (node.type() == pugi::node_element) {
      ++roots;
    }
  }

  if (roots != 1) {
    invalidXhtml("XML content must have exactly one document element");
  }

  DecodeBudget budget{0, limits.maxExpandedBytes};

  prepareTree(document, budget, namespaces, 0);

  return budget.used;
}

std::size_t parseXhtml(pugi::xml_document &document, std::span<const std::uint8_t> bytes, const Limits &limits,
                       XmlNamespaces &namespaces) {
  const auto decodedBytes = parseXmlContent(document, bytes, limits, namespaces);

  const auto element = document.document_element();
  const auto uri = namespaces.resolve(element, element.name());

  const MarkupNode root(element, &namespaces, uri.empty());

  if (root.name() != "html") {
    invalidXhtml("EPUB XHTML must have an XHTML html document element");
  }

  std::size_t bodies{};

  for (auto item = root.firstChild(); item; item = item.nextSibling()) {
    if (item.name() == "body") {
      ++bodies;
    }
  }

  if (bodies != 1) {
    invalidXhtml("EPUB XHTML must have exactly one XHTML body element");
  }

  return decodedBytes;
}
} // namespace reader::formats
