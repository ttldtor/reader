// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "reader/document.hpp"
#include "reader/page_layout.hpp"
#include "reader/text_encoding.hpp"
#include "reader/text_file.hpp"
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <portals/document_view.hpp>
#include <portals/managed_diagnostics.hpp>
#include <portals/widget_types.hpp>
#include <string>
#include <string_view>
#include <variant>

namespace reader::bounded_ui {
/** @brief Notice shown when a native bounded-view admission reports backpressure. */
inline constexpr std::string_view BUSY_NOTICE =
  "Reading is busy or backpressured; command was not accepted. Retry after preparation finishes.";

/** @brief Classify a managed failure that represents rejected bounded-view admission.
 * @param error Owning managed failure to inspect without reporting or mutating scene state.
 * @return True when the original tree or source cause is WOULD_BLOCK.
 */
inline bool wouldBlock(const portals::ManagedError &error) noexcept {
  if (const auto *tree = std::get_if<portals::TreeError>(&error.cause)) {
    return *tree == portals::TreeError::WOULD_BLOCK;
  }

  return error.source && *error.source == portals::SourceError::WOULD_BLOCK;
}

/** @brief Map a Reader text codec to the bounded SDK decoder selection.
 * @param encoding Caller-requested codec or AUTO policy.
 * @return Native decoder encoding, or nullopt for codecs outside the bounded backend.
 */
inline std::optional<portals::DocumentEncoding> documentEncoding(TextEncoding encoding) noexcept {
  using portals::DocumentEncoding;

  switch (encoding) {
  case TextEncoding::AUTO:
  case TextEncoding::STRICT_AUTO:
    return DocumentEncoding::UNRESOLVED;
  case TextEncoding::UTF8:
    return DocumentEncoding::UTF8;
  case TextEncoding::UTF16_LE:
    return DocumentEncoding::UTF16LE;
  case TextEncoding::UTF16_BE:
    return DocumentEncoding::UTF16BE;
  case TextEncoding::UTF32_LE:
    return DocumentEncoding::UTF32LE;
  case TextEncoding::UTF32_BE:
    return DocumentEncoding::UTF32BE;
  case TextEncoding::WINDOWS_1251:
    return DocumentEncoding::WINDOWS1251;
  case TextEncoding::WINDOWS_1252:
    return DocumentEncoding::WINDOWS1252;
  default:
    return std::nullopt;
  }
}

/** @brief Build the bounded viewer policy shared by mounted scenes.
 * @param layout Reader page layout; two pages requests two native columns.
 * @param requested Active bounded source codec, or empty before any bounded source binds.
 * @return Strict NUL-rejecting plain projection config; construction performs no source I/O.
 */
inline portals::DocumentViewConfig viewConfig(PageLayout layout, std::optional<TextEncoding> requested = {}) {
  portals::DocumentViewConfig config;

  config.columnCount = layout == PageLayout::TWO_PAGES ? 2 : 1;
  config.language = portals::DocumentLanguage::PLAIN;
  config.syntax = portals::DocumentSyntaxPolicy::AUTO;
  config.decoder.hint = portals::DocumentEncoding::UTF8;
  config.decoder.policy = portals::DocumentDecodePolicy::STRICT_MODE;
  config.decoder.workLimit = TextFileOptions{}.workBytes;
  config.decoder.rejectNul = true;

  if (requested) {
    config.decoder.explicitEncoding = documentEncoding(*requested).value_or(portals::DocumentEncoding::UNRESOLVED);
  }

  return config;
}

/** @brief Bounded viewer status inputs rendered without source reads or invented totals. */
struct StatusPresentation {
  BookFormat format{BookFormat::TEXT};        ///< Classified TEXT or SOURCE format.
  TextEncoding requested{TextEncoding::AUTO}; ///< Requested codec policy, including AUTO provisional.
  std::optional<TextLayoutInfo> layout;       ///< Effective literal layout metadata when available.
  std::uint8_t requestedColumns{1};           ///< Requested one/two TEXT columns.
  portals::DocumentViewStatus status;         ///< Last admitted scalar status.
};

/** @brief Format original-byte progress and bounded flags for the reader status bar.
 * @param value Owned status inputs; no source operation or text materialization occurs.
 * @return Single-line English status with original byte progress, known extent and honest provisional state.
 */
inline std::string statusText(const StatusPresentation &value) {
  std::string text(formatName(value.format));

  if (value.status.byteExtent) {
    text += std::format(" | byte {} / {}", value.status.byteOffset, *value.status.byteExtent);
  } else {
    text += std::format(" | byte {} / extent unknown", value.status.byteOffset);
  }

  if (value.status.logicalLine) {
    text += std::format(" | line {}", *value.status.logicalLine);
  }

  if (value.requested == TextEncoding::AUTO || value.requested == TextEncoding::STRICT_AUTO) {
    text +=
      std::format(" | {} provisional (UTF-8 hint)", value.requested == TextEncoding::AUTO ? "AUTO" : "STRICT_AUTO");
  } else {
    text += std::format(" | {} (explicit)", textEncodingName(value.requested));
  }

  if (value.layout) {
    const auto mode = value.layout->mode == TextMode::LITERAL ? "literal" : "reflow";
    text += std::format(" | {} ({})", mode, value.layout->automatic ? "auto" : "explicit");
  }

  if (value.requestedColumns == 2) {
    if (value.status.effectiveColumnCount == 2) {
      text += " | 2 columns";
    } else if (value.status.effectiveColumnCount == 1) {
      text += " | 2 columns requested (1 this window)";
    } else {
      text += " | 2 columns requested";
    }
  } else {
    text += std::format(" | {} column", value.status.effectiveColumnCount == 2 ? "2" : "1");
  }

  if (value.status.error) {
    text += std::format(" | source error {}", static_cast<int>(value.status.error->code));
  }

  if (value.status.preparing) {
    text += " | loading";
  }

  if (value.status.waiting) {
    text += " | waiting";
  }

  if (value.status.backpressured) {
    text += " | backpressured";
  }

  if (value.status.finalEnd) {
    text += " | end";
  }

  if (value.status.anchorBeyondExtent) {
    text += " | anchor beyond extent";
  }

  return text;
}
} // namespace reader::bounded_ui
