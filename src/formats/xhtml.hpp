#pragma once
#include "internal.hpp"

namespace reader::formats {
class XmlNamespaces;
// Owns decoded values in document; no external DTD resolution or escaped-data reparse.
std::size_t parseXhtml(pugi::xml_document &document, std::span<const std::uint8_t> bytes,
                       const Limits &limits, XmlNamespaces &namespaces);
} // namespace reader::formats
