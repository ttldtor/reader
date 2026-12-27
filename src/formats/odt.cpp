// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"
#include "office_package.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace reader::formats {
namespace {
constexpr std::string_view MIME_TYPE = "application/vnd.oasis.opendocument.text";
constexpr std::string_view OFFICE = "urn:oasis:names:tc:opendocument:xmlns:office:1.0";
constexpr std::string_view TEXT = "urn:oasis:names:tc:opendocument:xmlns:text:1.0";
constexpr std::string_view STYLE = "urn:oasis:names:tc:opendocument:xmlns:style:1.0";
constexpr std::string_view DRAW = "urn:oasis:names:tc:opendocument:xmlns:drawing:1.0";
constexpr std::string_view FO = "urn:oasis:names:tc:opendocument:xmlns:xsl-fo-compatible:1.0";
constexpr std::string_view XLINK = "http://www.w3.org/1999/xlink";
constexpr std::string_view TABLE = "urn:oasis:names:tc:opendocument:xmlns:table:1.0";
constexpr std::string_view MANIFEST = "urn:oasis:names:tc:opendocument:xmlns:manifest:1.0";
constexpr std::string_view DC = "http://purl.org/dc/elements/1.1/";
constexpr std::string_view META = "urn:oasis:names:tc:opendocument:xmlns:meta:1.0";
constexpr std::string_view SVG = "urn:oasis:names:tc:opendocument:xmlns:svg-compatible:1.0";
constexpr unsigned MAX_ODT_DEPTH = 256;
constexpr std::size_t MAX_INTEGER_BYTES = 32;
constexpr std::size_t MAX_STYLE_NAME_PROBE_BYTES = 128;

[[noreturn]] void invalidOdt(std::string_view message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string(message));
}

void depthCheck(unsigned depth) {
  requireSize(depth, MAX_ODT_DEPTH, "ODT nesting");
}

std::size_t unsignedValue(std::string_view value, std::size_t fallback) {
  if (value.empty()) {
    return fallback;
  }

  requireSize(value.size(), MAX_INTEGER_BYTES, "ODT integer token");

  if (value.starts_with('+')) {
    value.remove_prefix(1);
  }

  if (value.empty()) {
    invalidOdt("Invalid ODT integer");
  }

  std::size_t result{};
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);

  if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
    invalidOdt("Invalid or overflowing ODT integer");
  }

  return result;
}

std::optional<double> paragraphLength(std::string_view text, bool horizontal) {
  if (text.empty() || text.size() > MAX_INTEGER_BYTES) {
    return {};
  }
  double value{};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || !std::isfinite(value)) {
    return {};
  }
  const std::string_view unit(parsed.ptr, text.data() + text.size());
  constexpr double POINTS_PER_INCH = 72;
  constexpr double CENTIMETERS_PER_INCH = 2.54;
  constexpr double MILLIMETERS_PER_INCH = 25.4;
  constexpr double POINTS_PER_PICA = 12;
  constexpr double NOMINAL_TEXT_POINTS = 468;
  constexpr double NOMINAL_LINE_POINTS = 12;
  constexpr double MAX_SPACING_ROWS = 32;
  if (unit == "%") {
    if (!horizontal) {
      return {};
    }
    return std::clamp(value / 100, -1.0, 1.0);
  }
  if (unit == "in")
    value *= POINTS_PER_INCH;
  else if (unit == "cm")
    value *= POINTS_PER_INCH / CENTIMETERS_PER_INCH;
  else if (unit == "mm")
    value *= POINTS_PER_INCH / MILLIMETERS_PER_INCH;
  else if (unit == "pc")
    value *= POINTS_PER_PICA;
  else if (unit != "pt" && !(unit.empty() && value == 0))
    return {};
  return horizontal ? std::clamp(value / NOMINAL_TEXT_POINTS, -1.0, 1.0)
                    : std::clamp(value / NOMINAL_LINE_POINTS, 0.0, MAX_SPACING_ROWS);
}

struct Properties {
  AuthoredParagraphGeometry geometry;
  std::optional<bool> bold;
  std::optional<bool> italic;
  std::optional<bool> underline;
  std::optional<Alignment> alignment;
  std::optional<unsigned> heading;
  bool code{};
};

void overlay(Properties &destination, const Properties &source) {
  destination.geometry.overlay(source.geometry);
  if (source.bold) {
    destination.bold = source.bold;
  }

  if (source.italic) {
    destination.italic = source.italic;
  }

  if (source.underline) {
    destination.underline = source.underline;
  }

  if (source.alignment) {
    destination.alignment = source.alignment;
  }

  if (source.heading) {
    destination.heading = source.heading;
  }

  destination.code = destination.code || source.code;
}

enum class StyleState {
  UNRESOLVED,
  RESOLVING,
  READY
};

enum class Family {
  PARAGRAPH,
  TEXT
};

struct Style {
  OfficeXml *xml{};
  pugi::xml_node node;
  Family family{};
  Properties effective;
  StyleState state{StyleState::UNRESOLVED};
};

using StyleMap = std::unordered_map<std::string_view, Style>;

struct ListLevel {
  bool numbered{};
  std::size_t start{1};
};

using ListStyle = std::unordered_map<unsigned, ListLevel>;

struct Note {
  pugi::xml_node node;
  std::size_t number{};
  std::string citation;
  std::size_t references{};
  bool queued{};
};

struct NodeCost {
  std::size_t visits{1};
  std::size_t bytes{};
};

struct NodeHash {
  std::size_t operator()(pugi::xml_node node) const noexcept {
    return node.hash_value();
  }
};

class Odt {
public:
  Odt(OfficePackage &package, const Limits &limits)
      : package(package), limits(limits), writer(document, limits, limits.maxTextParagraphBytes) {
  }

  Document load() {
    package.expectMimeType(MIME_TYPE);
    validateManifest();
    content = &readXml("content.xml");

    const auto root = content->document.document_element();
    const auto body = content->child(root, OFFICE, "body");
    const auto text = content->child(body, OFFICE, "text");

    if (!content->is(root, OFFICE, "document-content") || !text) {
      invalidOdt("ODT content.xml has no text document body");
    }

    loadMetadata();
    loadStyles();
    indexNotes(text, 0);
    walkBlocks(text, 0);
    writer.flush();

    for (std::size_t index = 0; index < noteQueue.size(); ++index) {
      auto &note = *noteQueue[index];

      writer.anchor(noteTarget(note));
      writer.paragraph(0, {});
      writer.text("[" + note.citation + "] ", {});
      walkBlocks(content->child(note.node, TEXT, "note-body"), 0, true);
      writer.flush();
    }

    // Resolve the whole queue first, including references discovered inside a
    // later body. Every reference then receives exactly one return link.
    for (const auto *note : noteQueue) {
      writer.paragraph(0, {});
      writer.text("[" + note->citation + "] ", {});

      for (std::size_t reference = 0; reference < note->references; ++reference) {
        Span link;

        link.link = referenceTarget(*note, reference);
        link.underline = true;
        writer.text(" [back " + std::to_string(reference + 1) + "]", link);
      }

      writer.flush();
    }

    if (document.blocks.empty() || std::ranges::any_of(document.anchors, [&](const auto &entry) {
          return entry.second >= document.blocks.size();
        })) {
      count(document.blocks.size(), "Too many ODT blocks");
      document.blocks.emplace_back(Paragraph{});
    }

    resolveBookLinks(document);

    for (const auto &block : document.blocks) {
      if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
        for (const auto &span : paragraph->spans) {
          if (!span.link.empty() && !document.anchors.contains(span.link)) {
            invalidOdt("ODT link names a missing internal target");
          }
        }
      }
    }

    return std::move(document);
  }

private:
  OfficePackage &package;
  const Limits &limits;
  Document document;
  BlockWriter writer;
  std::vector<std::unique_ptr<OfficeXml>> owners;
  OfficeXml *content{};
  StyleMap paragraphStyles;
  StyleMap textStyles;
  StyleMap automaticParagraphStyles;
  StyleMap automaticTextStyles;
  Properties defaultParagraph;
  Properties defaultText;
  std::unordered_map<std::string_view, ListStyle> listStyles;
  std::unordered_map<std::string_view, ListStyle> automaticListStyles;
  std::unordered_map<std::string_view, Note> notes;
  std::vector<Note *> noteQueue;
  std::unordered_set<std::string_view> bookmarks;
  std::size_t auxiliaryBytes{};
  std::size_t expansionUnits{};
  std::size_t byteWork{};
  std::unordered_map<pugi::xml_node, NodeCost, NodeHash> nodeCosts;
  std::size_t noteReferences{};
  std::size_t codeGroup{};
  std::string pendingPrefix;

  void count(std::size_t current, std::string_view message) const {
    if (current >= limits.maxBlocks) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::string(message));
    }
  }

  void chargeAuxiliary(std::size_t bytes) {
    if (bytes > limits.maxExpandedBytes - auxiliaryBytes) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "ODT auxiliary text exceeds the expanded-content limit");
    }

    auxiliaryBytes += bytes;
  }

  OfficeXml &readXml(std::string_view name) {
    count(owners.size(), "Too many ODT XML parts");

    auto xml = package.readXml(name);
    auto &result = *xml;

    owners.push_back(std::move(xml));

    return result;
  }

  void scanEncryption(const OfficeXml &xml, pugi::xml_node node, unsigned depth) {
    depthCheck(depth);

    if (xml.is(node, MANIFEST, "encryption-data")) {
      throw ReaderError(ErrorCode::UNSUPPORTED_DRM, "Encrypted ODT content is not supported");
    }

    for (const auto child : node.children()) {
      scanEncryption(xml, child, depth + 1);
    }
  }

  void validateManifest() {
    auto &xml = readXml("META-INF/manifest.xml");
    const auto root = xml.document.document_element();

    if (!xml.is(root, MANIFEST, "manifest")) {
      invalidOdt("Invalid ODT manifest root");
    }

    scanEncryption(xml, root, 0);

    std::unordered_set<std::string_view> paths;

    for (const auto node : root.children()) {
      if (!xml.is(node, MANIFEST, "file-entry")) {
        continue;
      }

      count(paths.size(), "Too many ODT manifest entries");

      const auto path = xml.attribute(node, MANIFEST, "full-path");

      if (path.empty() || !paths.insert(path).second) {
        invalidOdt("Invalid or duplicate ODT manifest entry");
      }

      if (path == "/" && xml.attribute(node, MANIFEST, "media-type") != MIME_TYPE) {
        invalidOdt("ODT manifest document type disagrees with mimetype");
      }
    }
  }

  std::string plainText(pugi::xml_node node) {
    std::string result;

    for (const auto child : node.children()) {
      visit(child);

      if (child.type() == pugi::node_pcdata || child.type() == pugi::node_cdata) {
        const std::string_view value(child.value());

        if (value.size() > limits.maxTextParagraphBytes - result.size()) {
          throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "ODT metadata exceeds the paragraph limit");
        }

        chargeAuxiliary(value.size());
        result.append(value);
      }
    }

    return result;
  }

  void loadMetadata() {
    if (!package.contains("meta.xml")) {
      return;
    }

    auto &xml = readXml("meta.xml");
    const auto root = xml.document.document_element();
    const auto meta = xml.child(root, OFFICE, "meta");

    if (!xml.is(root, OFFICE, "document-meta") || !meta) {
      invalidOdt("Invalid ODT metadata root");
    }

    document.title = plainText(xml.child(meta, DC, "title"));
    document.author = plainText(xml.child(meta, DC, "creator"));
    document.language = declaredNaturalLanguage(xml.child(meta, DC, "language").child_value());

    if (document.author.empty()) {
      document.author = plainText(xml.child(meta, META, "initial-creator"));
    }
  }

  static bool codeStyle(std::string_view name) {
    if (name.size() > MAX_STYLE_NAME_PROBE_BYTES) {
      return false;
    }

    std::string decoded;

    for (std::size_t offset = 0; offset < name.size();) {
      unsigned value{};
      const auto end = name[offset] == '_' ? name.find('_', offset + 1) : std::string_view::npos;

      if (end != std::string_view::npos && end - offset <= 3) {
        const auto parsed = std::from_chars(name.data() + offset + 1, name.data() + end, value, 16);

        if (parsed.ec == std::errc{} && parsed.ptr == name.data() + end && value > 0 && value < 128) {
          offset = end + 1;
        } else {
          value = static_cast<unsigned char>(name[offset++]);
        }
      } else {
        value = static_cast<unsigned char>(name[offset++]);
      }

      decoded += value >= 'A' && value <= 'Z' ? static_cast<char>(value + 'a' - 'A') : static_cast<char>(value);
    }

    return decoded == "code" || decoded == "source" || decoded == "source code" || decoded == "sourcecode" ||
           decoded == "codeblock" || decoded == "preformatted" || decoded == "preformatted text" ||
           decoded == "verbatim";
  }

  Properties readProperties(const OfficeXml &xml, pugi::xml_node node) {
    Properties properties;
    const auto text = xml.child(node, STYLE, "text-properties");
    const auto paragraph = xml.child(node, STYLE, "paragraph-properties");
    const auto weight = xml.attribute(text, FO, "font-weight");
    const auto italic = xml.attribute(text, FO, "font-style");
    const auto underline = xml.attribute(text, STYLE, "text-underline-style");
    const auto align = xml.attribute(paragraph, FO, "text-align");
    const auto outline = xml.attribute(node, STYLE, "default-outline-level");
    const auto geometry = [&](std::string_view name, bool horizontal, double &value, bool &present) {
      if (const auto parsed = paragraphLength(xml.attribute(paragraph, FO, name), horizontal)) {
        value = *parsed;
        present = true;
      }
    };
    geometry("margin-left", true, properties.geometry.value.leftInset, properties.geometry.present.leftInset);
    geometry("margin-right", true, properties.geometry.value.rightInset, properties.geometry.present.rightInset);
    geometry("text-indent", true, properties.geometry.value.firstLineIndent,
             properties.geometry.present.firstLineIndent);
    geometry("margin-top", false, properties.geometry.value.spaceBefore, properties.geometry.present.spaceBefore);
    geometry("margin-bottom", false, properties.geometry.value.spaceAfter, properties.geometry.present.spaceAfter);

    if (!weight.empty()) {
      properties.bold = weight == "bold" || weight == "bolder" || weight == "600" || weight == "700" ||
                        weight == "800" || weight == "900";
    }

    if (!italic.empty()) {
      properties.italic = italic == "italic" || italic == "oblique";
    }

    if (!underline.empty()) {
      properties.underline = underline != "none";
    }

    if (align == "left" || align == "start") {
      properties.alignment = Alignment::LEFT;
    } else if (align == "center") {
      properties.alignment = Alignment::CENTER;
    } else if (align == "right" || align == "end") {
      properties.alignment = Alignment::RIGHT;
    } else if (align == "justify") {
      properties.alignment = Alignment::JUSTIFY;
    }

    if (!outline.empty()) {
      const auto level = unsignedValue(outline, 0);

      requireSize(level, MAX_ODT_DEPTH, "ODT outline level");
      properties.heading = static_cast<unsigned>(level);
    }

    properties.code =
      codeStyle(xml.attribute(node, STYLE, "name")) || codeStyle(xml.attribute(node, STYLE, "display-name"));

    return properties;
  }

  StyleMap &styleMap(Family family, bool automatic) {
    if (family == Family::PARAGRAPH) {
      return automatic ? automaticParagraphStyles : paragraphStyles;
    }

    return automatic ? automaticTextStyles : textStyles;
  }

  Style *findStyle(std::string_view name, Family family, bool preferAutomatic = true) {
    auto &preferred = styleMap(family, preferAutomatic);

    if (const auto found = preferred.find(name); found != preferred.end()) {
      return &found->second;
    }

    auto &other = styleMap(family, !preferAutomatic);
    const auto found = other.find(name);

    return found == other.end() ? nullptr : &found->second;
  }

  Properties &resolveStyle(Style &style, unsigned depth = 0) {
    depthCheck(depth);

    if (style.state == StyleState::READY) {
      return style.effective;
    }

    if (style.state == StyleState::RESOLVING) {
      invalidOdt("Cyclic ODT style inheritance");
    }

    style.state = StyleState::RESOLVING;

    const auto parentName = style.xml->attribute(style.node, STYLE, "parent-style-name");

    if (!parentName.empty()) {
      if (auto *parent = findStyle(parentName, style.family, false)) {
        style.effective = resolveStyle(*parent, depth + 1);
      }
    }

    overlay(style.effective, readProperties(*style.xml, style.node));
    style.state = StyleState::READY;

    return style.effective;
  }

  void collectStyles(OfficeXml &xml, pugi::xml_node container, bool automatic) {
    for (const auto node : container.children()) {
      if (xml.is(node, STYLE, "default-style")) {
        const auto family = xml.attribute(node, STYLE, "family");

        if (family == "paragraph") {
          overlay(defaultParagraph, readProperties(xml, node));
        } else if (family == "text") {
          overlay(defaultText, readProperties(xml, node));
        }
      } else if (xml.is(node, STYLE, "style")) {
        const auto familyName = xml.attribute(node, STYLE, "family");

        if (familyName != "paragraph" && familyName != "text") {
          continue;
        }

        const auto family = familyName == "paragraph" ? Family::PARAGRAPH : Family::TEXT;
        auto &styles = styleMap(family, automatic);

        count(styles.size(), "Too many ODT styles");

        const auto name = xml.attribute(node, STYLE, "name");

        if (name.empty() || !styles.emplace(name, Style{&xml, node, family}).second) {
          invalidOdt("Invalid or duplicate ODT style");
        }
      } else if (xml.is(node, TEXT, "list-style")) {
        collectListStyle(xml, node, automatic);
      }
    }
  }

  void collectListStyle(const OfficeXml &xml, pugi::xml_node node, bool automatic) {
    auto &styles = automatic ? automaticListStyles : listStyles;

    count(styles.size(), "Too many ODT list styles");

    const auto name = xml.attribute(node, STYLE, "name");
    ListStyle levels;

    for (const auto child : node.children()) {
      const bool numbered = xml.is(child, TEXT, "list-level-style-number");

      if (!numbered && !xml.is(child, TEXT, "list-level-style-bullet")) {
        continue;
      }

      const auto level = unsignedValue(xml.attribute(child, TEXT, "level"), 1);
      const auto start = unsignedValue(xml.attribute(child, TEXT, "start-value"), 1);

      if (level == 0 || level > MAX_ODT_DEPTH || start == 0 ||
          !levels.emplace(static_cast<unsigned>(level), ListLevel{numbered, start}).second) {
        invalidOdt("Invalid or duplicate ODT list level");
      }
    }

    if (name.empty() || !styles.emplace(name, std::move(levels)).second) {
      invalidOdt("Invalid or duplicate ODT list style");
    }
  }

  void loadStyles() {
    if (package.contains("styles.xml")) {
      auto &xml = readXml("styles.xml");
      const auto root = xml.document.document_element();

      if (!xml.is(root, OFFICE, "document-styles")) {
        invalidOdt("Invalid ODT styles root");
      }

      collectStyles(xml, xml.child(root, OFFICE, "styles"), false);
      // Automatic styles in styles.xml belong to master-page content, which
      // this body importer does not traverse. Their names have a separate scope.
    }

    collectStyles(*content, content->child(content->document.document_element(), OFFICE, "automatic-styles"), true);

    for (auto *styles : {&paragraphStyles, &textStyles, &automaticParagraphStyles, &automaticTextStyles}) {
      for (auto &[name, style] : *styles) {
        resolveStyle(style);
      }
    }
  }

  bool ignored(pugi::xml_node node) const {
    return content->is(node, OFFICE, "scripts") || content->is(node, OFFICE, "binary-data") ||
           content->is(node, TEXT, "tracked-changes") || content->is(node, TEXT, "hidden-text") ||
           content->is(node, TEXT, "hidden-paragraph") || content->is(node, DRAW, "object") ||
           content->is(node, DRAW, "object-ole");
  }

  bool traversable(pugi::xml_node node) const {
    std::string_view name(node.name());
    const auto colon = name.find(':');

    if (colon != std::string_view::npos) {
      name.remove_prefix(colon + 1);
    }

    return content->is(node, TEXT, name) || content->is(node, TABLE, name) || content->is(node, DRAW, "frame") ||
           content->is(node, DRAW, "text-box") || content->is(node, DRAW, "g");
  }

  void indexNotes(pugi::xml_node node, unsigned depth) {
    depthCheck(depth);

    if (ignored(node)) {
      return;
    }

    if (content->is(node, TEXT, "note")) {
      count(notes.size(), "Too many ODT notes");

      const auto id = content->attribute(node, TEXT, "id");
      const auto type = content->attribute(node, TEXT, "note-class");
      const auto body = content->child(node, TEXT, "note-body");

      if (id.empty() || !body || (!type.empty() && type != "footnote" && type != "endnote")) {
        invalidOdt("Invalid ODT note definition");
      }

      Note note;

      note.node = node;
      note.number = notes.size() + 1;
      note.citation = plainText(content->child(node, TEXT, "note-citation"));

      if (note.citation.empty()) {
        note.citation = std::to_string(note.number);
      }

      if (!notes.emplace(id, std::move(note)).second) {
        invalidOdt("Duplicate ODT note ID");
      }
    }

    for (const auto child : node.children()) {
      if (traversable(child)) {
        indexNotes(child, depth + 1);
      }
    }
  }

  static std::string noteTarget(const Note &note) {
    return "reader:odt:note:" + std::to_string(note.number);
  }

  static std::string referenceTarget(const Note &note, std::size_t reference) {
    return "reader:odt:ref:" + std::to_string(note.number) + ":" + std::to_string(reference);
  }

  void reference(std::string_view id, Span span) {
    const auto found = notes.find(id);

    if (found == notes.end()) {
      invalidOdt("ODT reference names a missing note");
    }

    count(noteReferences++, "Too many ODT note references");

    auto &note = found->second;

    if (!note.queued) {
      count(noteQueue.size(), "Too many referenced ODT notes");
      note.queued = true;
      noteQueue.push_back(&note);
    }

    writer.anchor(referenceTarget(note, note.references++));
    span.link = noteTarget(note);
    span.underline = true;
    writer.text("[" + note.citation + "]", span);
  }

  Properties paragraphProperties(pugi::xml_node node) {
    Properties properties = defaultText;

    overlay(properties, defaultParagraph);

    const auto name = content->attribute(node, TEXT, "style-name");

    if (auto *style = findStyle(name, Family::PARAGRAPH)) {
      overlay(properties, style->effective);
    }

    if (content->is(node, TEXT, "h")) {
      const auto level = unsignedValue(content->attribute(node, TEXT, "outline-level"), properties.heading.value_or(1));

      if (level == 0 || level > MAX_ODT_DEPTH) {
        invalidOdt("Invalid ODT heading level");
      }

      properties.heading = static_cast<unsigned>(level);
    }

    return properties;
  }

  static void applyProperties(Span &span, const Properties &properties) {
    if (properties.bold) {
      span.bold = *properties.bold;
    }

    if (properties.italic) {
      span.italic = *properties.italic;
    }

    if (properties.underline) {
      span.underline = *properties.underline;
    }

    span.code = span.code || properties.code;
  }

  std::string spaces(pugi::xml_node node, bool preformatted) {
    const auto count = unsignedValue(content->attribute(node, TEXT, "c"), 1);
    const std::size_t width = preformatted ? 1 : 2;

    if (count > limits.maxTextParagraphBytes / width || count > limits.maxExpandedBytes / width) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "ODT explicit space expansion exceeds the text limits");
    }

    chargeAuxiliary(count * width);

    std::string result;

    result.reserve(count * width);

    for (std::size_t index = 0; index < count; ++index) {
      // Ordinary reflow would collapse ASCII spaces. NBSP retains authored
      // explicit counts without giving the complete paragraph code styling.
      result += preformatted ? " " : "\xc2\xa0";
    }

    return result;
  }

  void collectTitle(pugi::xml_node node, std::string &title, bool preformatted, unsigned depth) {
    depthCheck(depth);
    visit(node);

    if (ignored(node) || content->is(node, TEXT, "note")) {
      return;
    }

    std::string expansion;
    std::string_view value;

    if (node.type() == pugi::node_pcdata || node.type() == pugi::node_cdata) {
      value = node.value();
    } else if (content->is(node, TEXT, "s")) {
      expansion = spaces(node, preformatted);
      value = expansion;
    } else if (content->is(node, TEXT, "tab") || content->is(node, TEXT, "line-break")) {
      value = " ";
    } else if (!traversable(node)) {
      return;
    }

    if (value.size() > limits.maxTextParagraphBytes - title.size()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "ODT heading exceeds the paragraph limit");
    }

    chargeAuxiliary(value.size());
    title.append(value);

    for (const auto child : node.children()) {
      collectTitle(child, title, preformatted, depth + 1);
    }
  }

  void restoreParagraph(const Properties &properties) {
    writer.paragraph(properties.heading.value_or(0), properties.alignment, properties.code, properties.geometry.value);
    writer.semantics(ParagraphRole::PROSE, properties.geometry.present);

    if (properties.code && codeGroup != 0) {
      writer.codeRegion(codeGroup, false, {});
    }
  }

  void paragraph(pugi::xml_node node, unsigned depth, bool continuation = false) {
    depthCheck(depth);
    visit(node);

    const auto properties = paragraphProperties(node);

    if (!continuation) {
      writer.flush();
    }

    if (!properties.code) {
      codeGroup = 0;
    } else if (codeGroup == 0) {
      codeGroup = writer.nextCodeGroup();
    }

    restoreParagraph(properties);

    if (properties.heading.value_or(0) != 0) {
      std::string title;

      collectTitle(node, title, properties.code, 0);
      writer.contents(std::move(title), writer.generatedTarget(), *properties.heading - 1);
    }

    Span span;

    applyProperties(span, properties);

    if (!pendingPrefix.empty()) {
      writer.text(pendingPrefix, {});
      pendingPrefix.clear();
    }

    inlineWalk(node, span, properties, depth + 1);

    if (!continuation) {
      writer.flush();
    }
  }

  std::string frameAlternative(pugi::xml_node node) {
    const auto description = content->child(node, SVG, "desc");

    return plainText(description ? description : content->child(node, SVG, "title"));
  }

  void frame(pugi::xml_node node, const Properties &properties) {
    for (const auto child : node.children()) {
      visit(child);
    }

    auto alternative = frameAlternative(node);
    bool foundImage{};

    for (const auto image : node.children()) {
      if (!content->is(image, DRAW, "image")) {
        continue;
      }

      // Multiple frame representations are alternatives, not separate images.
      if (foundImage) {
        continue;
      }

      foundImage = true;

      const auto href = content->attribute(image, XLINK, "href");
      std::string part;

      if (!href.empty() && !href.starts_with("//") && href.find(':') == std::string_view::npos) {
        part = package.resolve("content.xml", href);

        if (!package.contains(part)) {
          invalidOdt("ODT drawing references a missing image part");
        }
      }

      writer.image(std::move(part), std::move(alternative));
      restoreParagraph(properties);
    }

    for (const auto textBox : node.children()) {
      if (content->is(textBox, DRAW, "text-box")) {
        writer.flush();
        walkBlocks(textBox, 0);
        restoreParagraph(properties);
      }
    }
  }

  Span copiedStyle(const Span &span) {
    chargeAuxiliary(span.link.size());

    return span;
  }

  void inlineWalk(pugi::xml_node node, Span span, const Properties &properties, unsigned depth) {
    depthCheck(depth);
    visit(node);

    if (ignored(node)) {
      return;
    }

    if (node.type() == pugi::node_pcdata || node.type() == pugi::node_cdata) {
      writer.text(node.value(), span);

      return;
    }

    if (!traversable(node)) {
      return;
    }

    if (content->is(node, TEXT, "span")) {
      const auto name = content->attribute(node, TEXT, "style-name");

      if (auto *style = findStyle(name, Family::TEXT)) {
        applyProperties(span, style->effective);
      }
    } else if (content->is(node, TEXT, "a")) {
      const auto href = content->attribute(node, XLINK, "href");

      if (href.starts_with('#')) {
        chargeAuxiliary(href.size());
        span.link = internalTarget({}, href);
        span.underline = !span.link.empty();
      }
    } else if (content->is(node, TEXT, "s")) {
      writer.text(spaces(node, properties.code), span);

      return;
    } else if (content->is(node, TEXT, "tab")) {
      writer.text(properties.code ? "\t" : " ", span);

      return;
    } else if (content->is(node, TEXT, "line-break")) {
      if (properties.code) {
        writer.text("\n", span);
      } else {
        writer.flush();
        restoreParagraph(properties);
      }

      return;
    } else if (content->is(node, TEXT, "bookmark") || content->is(node, TEXT, "bookmark-start")) {
      count(bookmarks.size(), "Too many ODT bookmarks");

      const auto name = content->attribute(node, TEXT, "name");

      if (name.empty() || !bookmarks.insert(name).second) {
        invalidOdt("Invalid or duplicate ODT bookmark");
      }

      chargeAuxiliary(name.size());
      chargeAuxiliary(1);
      writer.anchor("#" + std::string(name));

      return;
    } else if (content->is(node, TEXT, "bookmark-end")) {
      return;
    } else if (content->is(node, TEXT, "note")) {
      reference(content->attribute(node, TEXT, "id"), std::move(span));

      return;
    } else if (content->is(node, TEXT, "note-ref")) {
      reference(content->attribute(node, TEXT, "ref-name"), std::move(span));

      return;
    } else if (content->is(node, DRAW, "frame")) {
      frame(node, properties);

      return;
    }

    for (const auto child : node.children()) {
      inlineWalk(child, copiedStyle(span), properties, depth + 1);
    }
  }

  void expansionBudget(std::size_t count) {
    if (count > limits.maxBlocks - expansionUnits) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "ODT repeated table/list expansion exceeds the work limit");
    }

    expansionUnits += count;
  }

  void visit(pugi::xml_node node) {
    auto found = nodeCosts.find(node);

    if (found == nodeCosts.end()) {
      count(nodeCosts.size(), "Too many ODT source nodes in the work cache");

      NodeCost cost;
      const auto addString = [&](const char *text) {
        const std::string_view value(text);

        if (value.size() > limits.maxExpandedBytes - cost.bytes) {
          throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "ODT source node exceeds the byte-work limit");
        }

        cost.bytes += value.size();
      };

      // Names and values borrow the immutable DOM. Measure each source node
      // once; revisits must not rescan giant attributes just to admit work.
      addString(node.name());
      addString(node.value());

      for (const auto attribute : node.attributes()) {
        count(cost.visits, "Too many ODT attributes on a source node");
        ++cost.visits;
        addString(attribute.name());
        addString(attribute.value());
      }

      found = nodeCosts.emplace(node, cost).first;
    }

    expansionBudget(found->second.visits);

    if (found->second.bytes > limits.maxExpandedBytes - byteWork) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "ODT repeated XML scans exceed the byte-work limit");
    }

    byteWork += found->second.bytes;
  }

  void list(pugi::xml_node node, unsigned depth, unsigned level = 1, std::string_view inheritedStyle = {}) {
    depthCheck(depth);
    requireSize(level, MAX_ODT_DEPTH, "ODT list level");

    if (!pendingPrefix.empty()) {
      writer.text(pendingPrefix, {});
      pendingPrefix.clear();
    }

    writer.flush();

    auto name = content->attribute(node, TEXT, "style-name");

    if (name.empty()) {
      name = inheritedStyle;
    }

    ListLevel format;

    const ListStyle *style{};

    if (const auto found = automaticListStyles.find(name); found != automaticListStyles.end()) {
      style = &found->second;
    } else if (const auto found = listStyles.find(name); found != listStyles.end()) {
      style = &found->second;
    }

    if (style) {
      if (const auto found = style->find(level); found != style->end()) {
        format = found->second;
      }
    }

    auto next = format.start;

    for (const auto item : node.children()) {
      visit(item);

      if (content->is(item, TEXT, "list-header")) {
        walkBlocks(item, depth + 1);

        continue;
      }

      if (!content->is(item, TEXT, "list-item")) {
        continue;
      }

      expansionBudget(1);
      next = unsignedValue(content->attribute(item, TEXT, "start-value"), next);

      if (next == 0 || next == std::numeric_limits<std::size_t>::max()) {
        invalidOdt("Invalid ODT list counter");
      }

      for (unsigned indent = 1; indent < level; ++indent) {
        pendingPrefix += "\xc2\xa0\xc2\xa0";
      }

      pendingPrefix += format.numbered ? std::to_string(next++) + ". " : "- ";

      for (const auto child : item.children()) {
        visit(child);

        if (content->is(child, TEXT, "list")) {
          list(child, depth + 1, level + 1, name);
        } else if (content->is(child, TEXT, "p") || content->is(child, TEXT, "h")) {
          paragraph(child, depth + 1);
        } else if (traversable(child) && !ignored(child)) {
          walkBlocks(child, depth + 1);
        }
      }

      if (!pendingPrefix.empty()) {
        writer.text(pendingPrefix, {});
        pendingPrefix.clear();
      }

      writer.flush();
    }
  }

  void tableRows(pugi::xml_node node, unsigned depth) {
    depthCheck(depth);

    for (const auto row : node.children()) {
      visit(row);

      if (!content->is(row, TABLE, "table-row")) {
        if (content->is(row, TABLE, "table-header-rows") || content->is(row, TABLE, "table-rows") ||
            content->is(row, TABLE, "table-row-group")) {
          tableRows(row, depth + 1);
        }

        continue;
      }

      const auto rowCount = unsignedValue(content->attribute(row, TABLE, "number-rows-repeated"), 1);

      if (rowCount == 0) {
        invalidOdt("Invalid ODT repeated row count");
      }

      expansionBudget(rowCount);

      for (std::size_t repeatedRow = 0; repeatedRow < rowCount; ++repeatedRow) {
        writer.flush();

        bool firstCell = true;

        for (const auto cell : row.children()) {
          visit(cell);

          if (!content->is(cell, TABLE, "table-cell") && !content->is(cell, TABLE, "covered-table-cell")) {
            continue;
          }

          const auto cellCount = unsignedValue(content->attribute(cell, TABLE, "number-columns-repeated"), 1);

          if (cellCount == 0) {
            invalidOdt("Invalid ODT repeated cell count");
          }

          expansionBudget(cellCount);

          for (std::size_t repeatedCell = 0; repeatedCell < cellCount; ++repeatedCell) {
            if (!firstCell) {
              writer.text(" | ", {});
            }

            firstCell = false;

            bool firstParagraph = true;

            for (const auto child : cell.children()) {
              visit(child);

              if (content->is(child, TEXT, "p") || content->is(child, TEXT, "h")) {
                if (!firstParagraph) {
                  writer.text(" / ", {});
                }

                firstParagraph = false;
                paragraph(child, depth + 1, true);
              } else if (content->is(child, TABLE, "table")) {
                tableRows(child, depth + 1);
              }
            }
          }
        }

        writer.flush();
      }
    }
  }

  void walkBlocks(pugi::xml_node node, unsigned depth, bool continuation = false) {
    depthCheck(depth);

    for (const auto child : node.children()) {
      visit(child);

      if (ignored(child)) {
        continue;
      }

      if (content->is(child, TEXT, "p") || content->is(child, TEXT, "h")) {
        paragraph(child, depth + 1, continuation);
        continuation = false;
      } else if (content->is(child, TEXT, "list")) {
        list(child, depth + 1);
        continuation = false;
      } else if (content->is(child, TABLE, "table")) {
        tableRows(child, depth + 1);
        continuation = false;
      } else if (content->is(child, DRAW, "frame")) {
        frame(child, {});
        continuation = false;
      } else if (traversable(child) && !content->is(child, TEXT, "note")) {
        walkBlocks(child, depth + 1, continuation);
        continuation = false;
      }
    }
  }
};
} // namespace

Document loadOdt(OfficePackage &package, const Limits &limits) {
  return Odt(package, limits).load();
}
} // namespace reader::formats
