// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/preferences.hpp"
#include "reader/position.hpp"
#include "state_file.hpp"
#include <charconv>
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
  if (mode != ThemeMode::AUTO && mode != ThemeMode::LIGHT && mode != ThemeMode::DARK && mode != ThemeMode::PAPER &&
      mode != ThemeMode::MIDNIGHT) {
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
  case ReadingWidthMode::COLUMN:
    reading = "column";
    break;
  case ReadingWidthMode::FULL_WIDTH:
    reading = "full-width";
    break;
  default:
    invalidDocumentView();
  }

  std::string_view source;
  switch (preferences.sourceWidth) {
  case SourceWidthMode::COLUMN:
    source = "column";
    break;
  case SourceWidthMode::FULL_WIDTH:
    source = "full-width";
    break;
  case SourceWidthMode::NO_WRAP:
    source = "no-wrap";
    break;
  default:
    invalidDocumentView();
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

namespace {
constexpr auto BOOK_STYLE_FILE = "book-style.xml";
constexpr std::uint32_t MAX_FIRST_LINE_CELLS = 8;
constexpr std::uint32_t MAX_PARAGRAPH_GAP_ROWS = 2;
constexpr std::uint32_t MAX_HEADING_GAP_ROWS = 3;

[[noreturn]] void invalidBookStyle() {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid book style preference");
}

std::string_view alignmentKey(Alignment alignment) {
  switch (alignment) {
  case Alignment::LEFT:
    return "left";
  case Alignment::CENTER:
    return "center";
  case Alignment::RIGHT:
    return "right";
  case Alignment::JUSTIFY:
    return "justify";
  }

  invalidBookStyle();
}

std::string_view hyphenationKey(HyphenationMode mode) {
  switch (mode) {
  case HyphenationMode::OFF:
    return "off";
  case HyphenationMode::AUTO:
    return "auto";
  case HyphenationMode::RUSSIAN:
    return "russian";
  case HyphenationMode::ENGLISH:
    return "english";
  }

  invalidBookStyle();
}

std::uint32_t bookStyleNumber(std::string_view value, std::uint32_t maximum) {
  std::uint32_t number{};
  const auto result = std::from_chars(value.data(), value.data() + value.size(), number);

  if (value.empty() || result.ec != std::errc{} || result.ptr != value.data() + value.size() || number > maximum) {
    invalidBookStyle();
  }

  return number;
}
} // namespace

BookStylePreferenceStore::BookStylePreferenceStore(std::filesystem::path directory)
    : directory_(PositionStore(std::move(directory)).directory()) {
}

std::optional<BookStylePreferences> BookStylePreferenceStore::load() const {
  const auto path = directory_ / BOOK_STYLE_FILE;
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);

  if (error == std::errc::no_such_file_or_directory) {
    return std::nullopt;
  }

  if (error) {
    ioError("Cannot inspect book style preference");
  }

  if (size > MAX_PREFERENCE_BYTES) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Book style preference exceeds its byte limit");
  }

  std::ifstream input(path, std::ios::binary);

  if (!input) {
    ioError("Cannot open book style preference");
  }

  std::string data(static_cast<std::size_t>(size), '\0');

  input.read(data.data(), static_cast<std::streamsize>(data.size()));

  if (input.bad() || input.gcount() != static_cast<std::streamsize>(data.size()) ||
      input.peek() != std::char_traits<char>::eof() || input.bad()) {
    ioError("Cannot read book style preference");
  }

  pugi::xml_document xml;
  const auto parsed =
    xml.load_buffer(data.data(), data.size(), pugi::parse_default | pugi::parse_fragment | pugi::parse_ws_pcdata);

  if (parsed.status == pugi::status_out_of_memory) {
    throw std::bad_alloc{};
  }

  if (!parsed) {
    invalidBookStyle();
  }

  pugi::xml_node root;

  for (const auto node : xml.children()) {
    if (node.type() == pugi::node_pcdata && documentViewWhitespace(node.value())) {
      continue;
    }

    if (node.type() != pugi::node_element || root || std::string_view(node.name()) != "book-style") {
      invalidBookStyle();
    }

    root = node;
  }

  if (!root) {
    invalidBookStyle();
  }

  for (const auto node : root.children()) {
    if (node.type() != pugi::node_pcdata || !documentViewWhitespace(node.value())) {
      invalidBookStyle();
    }
  }

  unsigned version{}, enabled{}, firstLine{}, paragraphGap{}, headingGap{}, alignment{}, hyphenation{};

  for (const auto attribute : root.attributes()) {
    const std::string_view name = attribute.name();

    if (name == "version")
      ++version;
    else if (name == "enabled")
      ++enabled;
    else if (name == "first-line-cells")
      ++firstLine;
    else if (name == "paragraph-gap-rows")
      ++paragraphGap;
    else if (name == "heading-gap-rows")
      ++headingGap;
    else if (name == "alignment")
      ++alignment;
    else if (name == "hyphenation")
      ++hyphenation;
    else
      invalidBookStyle();
  }

  if (version != 1 || enabled != 1 || firstLine != 1 || paragraphGap != 1 || headingGap != 1 || alignment != 1 ||
      hyphenation != 1 || std::string_view(root.attribute("version").value()) != "1") {
    invalidBookStyle();
  }

  BookStylePreferences preferences;
  const std::string_view enabledValue = root.attribute("enabled").value();

  if (enabledValue != "true" && enabledValue != "false") {
    invalidBookStyle();
  }

  preferences.enabled = enabledValue == "true";
  preferences.firstLineCells = bookStyleNumber(root.attribute("first-line-cells").value(), MAX_FIRST_LINE_CELLS);
  preferences.paragraphGapRows = bookStyleNumber(root.attribute("paragraph-gap-rows").value(), MAX_PARAGRAPH_GAP_ROWS);
  preferences.headingGapRows = bookStyleNumber(root.attribute("heading-gap-rows").value(), MAX_HEADING_GAP_ROWS);

  const std::string_view alignmentValue = root.attribute("alignment").value();
  if (alignmentValue == "left")
    preferences.alignment = Alignment::LEFT;
  else if (alignmentValue == "center")
    preferences.alignment = Alignment::CENTER;
  else if (alignmentValue == "right")
    preferences.alignment = Alignment::RIGHT;
  else if (alignmentValue == "justify")
    preferences.alignment = Alignment::JUSTIFY;
  else
    invalidBookStyle();

  const std::string_view hyphenationValue = root.attribute("hyphenation").value();
  if (hyphenationValue == "off")
    preferences.hyphenation = HyphenationMode::OFF;
  else if (hyphenationValue == "auto")
    preferences.hyphenation = HyphenationMode::AUTO;
  else if (hyphenationValue == "russian")
    preferences.hyphenation = HyphenationMode::RUSSIAN;
  else if (hyphenationValue == "english")
    preferences.hyphenation = HyphenationMode::ENGLISH;
  else
    invalidBookStyle();

  return preferences;
}

void BookStylePreferenceStore::save(BookStylePreferences preferences) const {
  if (preferences.firstLineCells > MAX_FIRST_LINE_CELLS || preferences.paragraphGapRows > MAX_PARAGRAPH_GAP_ROWS ||
      preferences.headingGapRows > MAX_HEADING_GAP_ROWS) {
    invalidBookStyle();
  }

  const auto alignment = alignmentKey(preferences.alignment);
  const auto hyphenation = hyphenationKey(preferences.hyphenation);
  const auto data = std::string("<book-style version=\"1\" enabled=\"") + (preferences.enabled ? "true" : "false") +
                    "\" first-line-cells=\"" + std::to_string(preferences.firstLineCells) + "\" paragraph-gap-rows=\"" +
                    std::to_string(preferences.paragraphGapRows) + "\" heading-gap-rows=\"" +
                    std::to_string(preferences.headingGapRows) + "\" alignment=\"" + std::string(alignment) +
                    "\" hyphenation=\"" + std::string(hyphenation) + "\"/>";
  std::error_code error;

  std::filesystem::create_directories(directory_, error);

  if (error) {
    ioError("Cannot create book style preference directory");
  }

  detail::atomicWrite(directory_ / BOOK_STYLE_FILE, data,
                      {"Cannot create temporary book style preference",
                       "Cannot allocate temporary book style preference",
                       "Cannot write or replace book style preference"});
}
} // namespace reader
