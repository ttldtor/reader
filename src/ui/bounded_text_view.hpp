// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "reader/document.hpp"
#include "reader/page_layout.hpp"
#include "reader/source_text.hpp"
#include "reader/syntax.hpp"
#include "reader/text_encoding.hpp"
#include "reader/text_file.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <format>
#include <fstream>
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

/** @brief Select an available native source profile without whole-file lexical work.
 * @param path Source filename; only SQL may read a prefix of at most 4096 bytes for dialect evidence.
 * @param format Classified format; ordinary text never acquires syntax by filename.
 * @param options Existing source syntax controls; AUTHOR and OFF do not infer lexical roles.
 * @return Supported native language, or PLAIN for disabled/unsupported source languages.
 * A MySQL executable-comment or dump header selects its native profile; generic SQL uses PostgreSQL.
 * The prefix is a heuristic language choice, never proof of a later fragment's lexical context.
 */
inline portals::DocumentLanguage sourceLanguage(const std::filesystem::path &path, BookFormat format,
                                                const SyntaxOptions &options) {
  using portals::DocumentLanguage;

  if (format != BookFormat::SOURCE || options.mode != SyntaxMode::AUTO) {
    return DocumentLanguage::PLAIN;
  }

  const auto hint = options.language.empty() ? sourceLanguageForPath(path) : std::string_view(options.language);
  const auto language = portals::documentLanguageFromName(hint);

  if (language != DocumentLanguage::POSTGRESQL_LEXICAL || !options.language.empty()) {
    return language;
  }

  constexpr std::size_t DIALECT_PROBE_BYTES = 4096;
  std::array<char, DIALECT_PROBE_BYTES> bytes{};
  std::ifstream input(path, std::ios::binary);

  input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));

  auto prefix = std::string_view(bytes.data(), static_cast<std::size_t>(input.gcount()));

  if (prefix.starts_with("\xef\xbb\xbf")) {
    prefix.remove_prefix(3);
  }

  const auto first = prefix.find_first_not_of(" \t\r\n");

  if (first != std::string_view::npos) {
    prefix.remove_prefix(first);
  }

  return prefix.starts_with("/*!") || prefix.starts_with("-- MySQL dump") || prefix.starts_with("-- MariaDB dump")
           ? DocumentLanguage::MYSQL_LEXICAL
           : language;
}

/** @brief Select the shared static code profile for a classified standalone source.
 * @param path Original source name; no source content is loaded.
 * @param format Already classified format, after strong container signatures.
 * @param options Explicit syntax policy and optional language override.
 * @param dialect Existing bounded SQL dialect evidence; explicit language selection retains precedence.
 * @return Static shared profile, or nullptr for OFF/AUTHOR/plain/unknown selections.
 */
inline const portals::CodeLanguageProfile *
sourceCodeProfile(const std::filesystem::path &path, BookFormat format, const SyntaxOptions &options,
                  portals::DocumentLanguage dialect = portals::DocumentLanguage::PLAIN) {
  if (format != BookFormat::SOURCE || options.mode != SyntaxMode::AUTO)
    return nullptr;
  const auto hint = options.language.empty() ? sourceLanguageForPath(path) : std::string_view(options.language);
  const auto *profile = portals::findCodeLanguage(hint);
  if (profile && profile->name == "sql" && options.language.empty() &&
      dialect == portals::DocumentLanguage::MYSQL_LEXICAL)
    return portals::findCodeLanguage("mysql");
  return profile && profile->name != "plain" ? profile : nullptr;
}

/** @brief Build the bounded viewer policy shared by mounted scenes.
 * @param layout Reader page layout; two pages requests two native columns.
 * @param requested Active bounded source codec, or empty before any bounded source binds.
 * @param language Native profile already selected for the current source.
 * @param lineNumbers Show proven physical-line numbers when explicitly requested.
 * @param code Static shared source-code profile; null preserves the native-only policy.
 * @param wrap Wrap source lines at the available column edge when true.
 * @return Strict NUL-rejecting bounded projection config; construction performs no source I/O.
 */
inline portals::DocumentViewConfig viewConfig(PageLayout layout, std::optional<TextEncoding> requested = {},
                                              portals::DocumentLanguage language = portals::DocumentLanguage::PLAIN,
                                              bool lineNumbers = false,
                                              const portals::CodeLanguageProfile *code = nullptr, bool wrap = true) {
  portals::DocumentViewConfig config;

  config.columnCount = layout == PageLayout::TWO_PAGES ? 2 : 1;
  config.wrap = wrap;
  // The shared profile owns both local preview and full refinement. Running
  // legacy AUTO prefix recovery beside it would duplicate I/O and workspace.
  config.language = code ? portals::DocumentLanguage::PLAIN : language;
  config.lineNumbers = lineNumbers;
  // Keep source colors local; recovery from a distant prefix is not a reading prerequisite.
  config.syntax = portals::DocumentSyntaxPolicy::PREVIEW;
  if (code) {
    config.codeSyntax.emplace();
    config.codeSyntax->language = code;
    config.syntax = portals::DocumentSyntaxPolicy::AUTO;
  }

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

/** @brief Describe displayed syntax accuracy and any stopped optional preparation.
 * @param status Last owning native observation; this function never starts lexical work.
 * @return Plain, exact or preview projection with a terminal limitation or active pending state.
 */
inline std::string syntaxText(const portals::DocumentViewStatus &status) {
  using portals::DocumentSyntaxAccuracy;
  using portals::DocumentSyntaxState;

  if ((status.language == portals::DocumentLanguage::PLAIN && status.codeLanguage.empty()) ||
      status.highlighting == DocumentSyntaxState::DISABLED) {
    return "plain";
  }

  std::string text = status.syntaxAccuracy == DocumentSyntaxAccuracy::EXACT     ? "exact"
                     : status.syntaxAccuracy == DocumentSyntaxAccuracy::PREVIEW ? "preview"
                                                                                : "plain";

  if (status.sourceHighlighting && status.syntaxAccuracy != DocumentSyntaxAccuracy::EXACT)
    return status.syntaxAccuracy == DocumentSyntaxAccuracy::NONE ? "pending" : text + " (refining)";
  switch (status.highlighting) {
  case DocumentSyntaxState::PENDING:
    return status.syntaxAccuracy == DocumentSyntaxAccuracy::NONE ? "pending" : text + " (refining)";
  case DocumentSyntaxState::UNSUPPORTED_PROFILE:
    return text + " (unsupported profile)";
  case DocumentSyntaxState::RESOURCE_LIMIT:
    return text + " (resource limit)";
  case DocumentSyntaxState::UNAVAILABLE:
    return text + " (unavailable)";
  case DocumentSyntaxState::REPLAY_UNAVAILABLE:
    return text + " (context unavailable)";
  default:
    return text;
  }
}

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

  if (value.format == BookFormat::SOURCE) {
    text += std::format(" | syntax {}", syntaxText(value.status));

    if (value.status.highlightErrorOffset) {
      text += std::format(" (limited at byte {})", *value.status.highlightErrorOffset);
    }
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
