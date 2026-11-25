// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "internal.hpp"

namespace reader::formats {
class XmlNamespaces;
// Generic preparation shares scalar/entity/namespace validation; no root-schema assertion.
std::size_t parseXmlContent(pugi::xml_document &document, std::span<const std::uint8_t> bytes, const Limits &limits,
                            XmlNamespaces &namespaces);

// Owns decoded values in document; no external DTD resolution or escaped-data reparse.
std::size_t parseXhtml(pugi::xml_document &document, std::span<const std::uint8_t> bytes, const Limits &limits,
                       XmlNamespaces &namespaces);
} // namespace reader::formats
