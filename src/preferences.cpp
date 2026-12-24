// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/preferences.hpp"
#include "reader/position.hpp"
#include "state_file.hpp"
#include <fstream>
#include <new>
#include <pugixml.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace reader {
namespace {
constexpr std::size_t MAX_PREFERENCE_BYTES = 4096;
constexpr auto FILE_NAME = "preferences.xml";

[[noreturn]] void ioError(const char *message) {
  throw ReaderError(ErrorCode::IO_ERROR, message);
}

[[noreturn]] void invalid() {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid theme preferences file");
}
} // namespace

ThemePreferenceStore::ThemePreferenceStore(std::filesystem::path directory)
    : directory_(PositionStore(std::move(directory)).directory()) {
}

const std::filesystem::path &ThemePreferenceStore::directory() const noexcept {
  return directory_;
}

std::optional<ThemeMode> ThemePreferenceStore::load() const {
  const auto path = directory_ / FILE_NAME;
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);

  if (error == std::errc::no_such_file_or_directory) {
    return std::nullopt;
  }

  if (error) {
    ioError("Cannot inspect theme preferences file");
  }

  if (size > MAX_PREFERENCE_BYTES) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Theme preferences file exceeds the configured limit");
  }

  std::ifstream input(path, std::ios::binary);

  if (!input) {
    ioError("Cannot open theme preferences file");
  }

  std::string data(static_cast<std::size_t>(size), '\0');

  input.read(data.data(), static_cast<std::streamsize>(data.size()));

  if (input.bad() || input.gcount() != static_cast<std::streamsize>(data.size())) {
    ioError("Cannot read theme preferences file");
  }

  if (input.peek() != std::char_traits<char>::eof()) {
    ioError("Theme preferences file changed while reading");
  }

  if (input.bad()) {
    ioError("Cannot read theme preferences file");
  }

  pugi::xml_document xml;
  const auto parsed =
    xml.load_buffer(data.data(), data.size(), pugi::parse_default | pugi::parse_fragment | pugi::parse_ws_pcdata);

  if (parsed.status == pugi::status_out_of_memory) {
    throw std::bad_alloc{};
  }

  if (!parsed) {
    invalid();
  }

  const auto whitespace = [](std::string_view text) {
    for (const auto ch : text) {
      if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
        return false;
      }
    }

    return true;
  };
  pugi::xml_node root;

  for (const auto node : xml.children()) {
    if (node.type() == pugi::node_pcdata && whitespace(node.value())) {
      continue;
    }

    if (node.type() != pugi::node_element || root || std::string_view(node.name()) != "preferences") {
      invalid();
    }

    root = node;
  }

  if (!root || std::string_view(root.attribute("version").value()) != "1") {
    invalid();
  }

  for (const auto node : root.children()) {
    if (node.type() != pugi::node_pcdata || !whitespace(node.value())) {
      invalid();
    }
  }

  unsigned versionCount{}, themeCount{};

  for (const auto attribute : root.attributes()) {
    const std::string_view name = attribute.name();

    if (name == "version") {
      ++versionCount;
    } else if (name == "theme") {
      ++themeCount;
    } else {
      invalid();
    }
  }

  const auto mode = parseThemeMode(root.attribute("theme").value());

  if (versionCount != 1 || themeCount != 1 || !mode) {
    invalid();
  }

  return mode;
}

void ThemePreferenceStore::save(ThemeMode mode) const {
  if (mode != ThemeMode::AUTO && mode != ThemeMode::LIGHT && mode != ThemeMode::DARK &&
      mode != ThemeMode::PAPER && mode != ThemeMode::MIDNIGHT) {
    invalid();
  }

  const std::string data = "<preferences version=\"1\" theme=\"" + std::string(themeModeName(mode)) + "\"/>";
  std::error_code error;

  std::filesystem::create_directories(directory_, error);

  if (error) {
    ioError("Cannot create theme preferences directory");
  }

  detail::atomicWrite(directory_ / FILE_NAME, data,
                      {"Cannot create temporary theme preferences file",
                       "Cannot allocate temporary theme preferences file",
                       "Cannot write or replace theme preferences file"});
}

namespace {
[[noreturn]] void invalidDocumentView() {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid document view preference");
}

GraphicFont parseGraphicFont(std::string_view value) {
  if (value == "serif")
    return GraphicFont::SERIF;

  if (value == "sans")
    return GraphicFont::SANS;

  if (value == "mono")
    return GraphicFont::MONO;

  invalidDocumentView();
}

std::string_view graphicFontKey(GraphicFont font) {
  switch (font) {
  case GraphicFont::SERIF:
    return "serif";
  case GraphicFont::SANS:
    return "sans";
  case GraphicFont::MONO:
    return "mono";
  }

  invalidDocumentView();
}

bool documentViewWhitespace(std::string_view text) {
  return text.find_first_not_of(" \t\r\n") == std::string_view::npos;
}
} // namespace

DocumentViewPreferenceStore::DocumentViewPreferenceStore(std::filesystem::path directory)
    : directory_(PositionStore(std::move(directory)).directory()) {
}

std::optional<DocumentViewPreferences> DocumentViewPreferenceStore::load() const {
  const auto path = directory_ / "view-options.xml";
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);

  if (error == std::errc::no_such_file_or_directory) {
    return std::nullopt;
  }

  if (error) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot inspect document view preference");
  }

  if (size > MAX_PREFERENCE_BYTES) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Document view preference exceeds its byte limit");
  }

  std::ifstream input(path, std::ios::binary);

  if (!input) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot open document view preference");
  }

  std::string data(static_cast<std::size_t>(size), '\0');

  input.read(data.data(), static_cast<std::streamsize>(data.size()));

  if (input.bad() || input.gcount() != static_cast<std::streamsize>(data.size()) ||
      input.peek() != std::char_traits<char>::eof() || input.bad()) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot read document view preference");
  }

  pugi::xml_document xml;
  const auto parsed =
    xml.load_buffer(data.data(), data.size(), pugi::parse_default | pugi::parse_fragment | pugi::parse_ws_pcdata);

  if (parsed.status == pugi::status_out_of_memory) {
    throw std::bad_alloc{};
  }

  if (!parsed) {
    invalidDocumentView();
  }

  pugi::xml_node root;

  for (const auto node : xml.children()) {
    if (node.type() == pugi::node_pcdata && documentViewWhitespace(node.value())) {
      continue;
    }

    if (node.type() != pugi::node_element || root || std::string_view(node.name()) != "document-view") {
      invalidDocumentView();
    }

    root = node;
  }

  if (!root) {
    invalidDocumentView();
  }

  const std::string_view version = root.attribute("version").value();
  if (version != "1" && version != "2" && version != "3") {
    invalidDocumentView();
  }

  for (const auto node : root.children()) {
    if (node.type() != pugi::node_pcdata || !documentViewWhitespace(node.value())) {
      invalidDocumentView();
    }
  }

  unsigned versions{}, lineNumbers{}, focusMarkers{}, readingWidths{}, sourceWidths{}, formulaFonts{}, labelFonts{};

  for (const auto attribute : root.attributes()) {
    const std::string_view name = attribute.name();

    if (name == "version") {
      ++versions;
    } else if (name == "source-line-numbers") {
      ++lineNumbers;
    } else if (name == "reading-focus-marker") {
      ++focusMarkers;
    } else if (name == "reading-width") {
      ++readingWidths;
    } else if (name == "source-width") {
      ++sourceWidths;
    } else if (name == "formula-font") {
      ++formulaFonts;
    } else if (name == "label-font") {
      ++labelFonts;
    } else {
      invalidDocumentView();
    }
  }

  const std::string_view lines = root.attribute("source-line-numbers").value();
  const std::string_view marker = root.attribute("reading-focus-marker").value();
  const auto validBool = [](std::string_view value) {
    return value == "true" || value == "false";
  };

  if (versions != 1 || lineNumbers != 1 || focusMarkers != 1 || !validBool(lines) || !validBool(marker) ||
      (version == "1" && (readingWidths != 0 || sourceWidths != 0)) ||
      (version != "1" && (readingWidths != 1 || sourceWidths != 1)) ||
      (version == "3" ? (formulaFonts != 1 || labelFonts != 1) : (formulaFonts != 0 || labelFonts != 0))) {
    invalidDocumentView();
  }

  DocumentViewPreferences preferences{lines == "true", marker == "true"};
  if (version != "1") {
    const std::string_view reading = root.attribute("reading-width").value();
    const std::string_view source = root.attribute("source-width").value();
    if (reading == "column") {
      preferences.readingWidth = ReadingWidthMode::COLUMN;
    } else if (reading == "full-width") {
      preferences.readingWidth = ReadingWidthMode::FULL_WIDTH;
    } else {
      invalidDocumentView();
    }

    if (source == "column") {
      preferences.sourceWidth = SourceWidthMode::COLUMN;
    } else if (source == "full-width") {
      preferences.sourceWidth = SourceWidthMode::FULL_WIDTH;
    } else if (source == "no-wrap") {
      preferences.sourceWidth = SourceWidthMode::NO_WRAP;
    } else {
      invalidDocumentView();
    }
  }

  if (version == "3") {
    preferences.formulaFont = parseGraphicFont(root.attribute("formula-font").value());
    preferences.labelFont = parseGraphicFont(root.attribute("label-font").value());
  }

  return preferences;
}

void DocumentViewPreferenceStore::save(DocumentViewPreferences preferences) const {
  std::string_view reading;
  switch (preferences.readingWidth) {
  case ReadingWidthMode::COLUMN: reading = "column"; break;
  case ReadingWidthMode::FULL_WIDTH: reading = "full-width"; break;
  default: invalidDocumentView();
  }

  std::string_view source;
  switch (preferences.sourceWidth) {
  case SourceWidthMode::COLUMN: source = "column"; break;
  case SourceWidthMode::FULL_WIDTH: source = "full-width"; break;
  case SourceWidthMode::NO_WRAP: source = "no-wrap"; break;
  default: invalidDocumentView();
  }

  const auto data = std::string("<document-view version=\"3\" source-line-numbers=\"") +
                    (preferences.sourceLineNumbers ? "true" : "false") + "\" reading-focus-marker=\"" +
                    (preferences.readingFocusMarker ? "true" : "false") + "\" reading-width=\"" + std::string(reading) +
                    "\" source-width=\"" + std::string(source) + "\" formula-font=\"" +
                    std::string(graphicFontKey(preferences.formulaFont)) + "\" label-font=\"" +
                    std::string(graphicFontKey(preferences.labelFont)) + "\"/>";
  std::error_code error;

  std::filesystem::create_directories(directory_, error);

  if (error) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot create document view preference directory");
  }

  detail::atomicWrite(directory_ / "view-options.xml", data,
                      {"Cannot create temporary document view preference",
                       "Cannot allocate temporary document view preference",
                       "Cannot write or replace document view preference"});
}
} // namespace reader
