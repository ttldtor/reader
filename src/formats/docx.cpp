// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "internal.hpp"
#include "office_package.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <limits>
#include <unordered_set>

namespace reader::formats {
namespace {
constexpr std::string_view WORD = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
constexpr std::string_view STRICT_WORD = "http://purl.oclc.org/ooxml/wordprocessingml/main";
constexpr std::string_view REL = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
constexpr std::string_view STRICT_REL = "http://purl.oclc.org/ooxml/officeDocument/relationships";
constexpr std::string_view PACKAGE_REL = "http://schemas.openxmlformats.org/package/2006/relationships";
constexpr std::string_view CORE_REL =
  "http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties";
constexpr std::string_view CORE_PROPERTIES = "http://schemas.openxmlformats.org/package/2006/metadata/core-properties";
constexpr std::string_view DUBLIN_CORE = "http://purl.org/dc/elements/1.1/";
constexpr std::string_view CONTENT_TYPES = "http://schemas.openxmlformats.org/package/2006/content-types";
constexpr std::string_view DRAWING = "http://schemas.openxmlformats.org/drawingml/2006/main";
constexpr std::string_view STRICT_DRAWING = "http://purl.oclc.org/ooxml/drawingml/main";
constexpr std::string_view WORD_DRAWING = "http://schemas.openxmlformats.org/drawingml/2006/wordprocessingDrawing";
constexpr std::string_view STRICT_WORD_DRAWING = "http://purl.oclc.org/ooxml/drawingml/wordprocessingDrawing";
constexpr std::string_view VML = "urn:schemas-microsoft-com:vml";
constexpr std::string_view MCE = "http://schemas.openxmlformats.org/markup-compatibility/2006";
constexpr unsigned MAX_DOCX_DEPTH = 256;
constexpr unsigned NUMBERING_LEVELS = 9;

[[noreturn]] void invalidDocx(std::string_view message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string(message));
}

bool word(const OfficeXml &xml, pugi::xml_node node, std::string_view name) {
  return xml.is(node, WORD, name) || xml.is(node, STRICT_WORD, name);
}

pugi::xml_node wordChild(const OfficeXml &xml, pugi::xml_node node, std::string_view name) {
  for (const auto child : node.children()) {
    if (word(xml, child, name)) {
      return child;
    }
  }

  return {};
}

std::string_view wordAttribute(const OfficeXml &xml, pugi::xml_node node, std::string_view name) {
  const auto value = xml.attribute(node, WORD, name);

  return value.empty() ? xml.attribute(node, STRICT_WORD, name) : value;
}

std::string_view relationAttribute(const OfficeXml &xml, pugi::xml_node node, std::string_view name) {
  const auto value = xml.attribute(node, REL, name);

  return value.empty() ? xml.attribute(node, STRICT_REL, name) : value;
}

bool contentContainer(const OfficeXml &xml, pugi::xml_node node) {
  std::string_view name(node.name());
  const auto colon = name.find(':');

  if (colon != std::string_view::npos) {
    name.remove_prefix(colon + 1);
  }

  return word(xml, node, name) || xml.is(node, MCE, "Choice") || xml.is(node, MCE, "Fallback");
}

bool relationshipType(std::string_view type, std::string_view suffix) {
  return (type.starts_with(REL) && type.substr(REL.size()) == suffix) ||
         (type.starts_with(STRICT_REL) && type.substr(STRICT_REL.size()) == suffix);
}

bool enabled(std::string_view value) {
  return value.empty() || value == "1" || value == "true" || value == "on";
}

std::int64_t integer(std::string_view value) {
  if (value.empty()) {
    invalidDocx("Missing DOCX integer attribute");
  }

  std::int64_t result{};
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);

  if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size()) {
    invalidDocx("Invalid DOCX integer attribute");
  }

  return result;
}

void depthCheck(unsigned depth) {
  requireSize(depth, MAX_DOCX_DEPTH, "DOCX nesting");
}

struct Relationship {
  std::string_view type;
  std::string_view target;
  bool external{};
};

using Relationships = std::unordered_map<std::string_view, Relationship>;

struct StyleProperties {
  AuthoredParagraphGeometry geometry;
  bool boldToggle{};
  bool italicToggle{};
  std::optional<bool> underline;
  std::optional<Alignment> alignment;
  std::optional<unsigned> heading;
  std::optional<std::int64_t> number;
  unsigned level{};
  bool code{};
};

enum class StyleState {
  UNRESOLVED,
  RESOLVING,
  READY
};

struct Style {
  pugi::xml_node node;
  std::string_view type;
  StyleProperties effective;
  StyleState state{StyleState::UNRESOLVED};
};

struct NumberLevel {
  bool present{};
  bool bullet{};
  bool hidden{};
  std::uint64_t start{1};
};

using Levels = std::array<NumberLevel, NUMBERING_LEVELS>;

struct Numbering {
  Levels levels;
  std::array<std::uint64_t, NUMBERING_LEVELS> next{};
  std::array<bool, NUMBERING_LEVELS> started{};
};

struct Part {
  OfficeXml *xml{};
  std::string path;
  Relationships relationships;
};

struct Note {
  Part *part{};
  pugi::xml_node node;
  std::string key;
  std::size_t references{};
  bool queued{};
  std::size_t ordinal{};
};

class Docx {
public:
  Docx(OfficePackage &package, const Limits &limits)
      : package(package), limits(limits), writer(document, limits, limits.maxTextParagraphBytes) {
  }

  Document load() {
    auto &root = readPart("");
    const auto *main = uniqueRelation(root.relationships, "/officeDocument", true);

    if (main->external) {
      invalidDocx("DOCX main document cannot be external");
    }

    mainPath = package.resolve({}, main->target);
    validateMainType();
    loadCoreProperties(root);

    auto &bodyPart = readPart(mainPath);
    const auto rootNode = bodyPart.xml->document.document_element();
    const auto body = wordChild(*bodyPart.xml, rootNode, "body");

    if (!word(*bodyPart.xml, rootNode, "document") || !body) {
      invalidDocx("DOCX main part has no WordprocessingML document body");
    }

    loadStyles(bodyPart);
    loadNumbering(bodyPart);
    loadNotes(bodyPart, false);
    loadNotes(bodyPart, true);
    walkBlocks(bodyPart, body, 0);
    writer.flush();

    // Queued notes can discover other notes. Each body is emitted once.
    for (std::size_t index = 0; index < noteQueue.size(); ++index) {
      auto &note = *noteQueue[index];

      writer.anchor("reader:docx:note:" + note.key);
      writer.paragraph(0, {});
      writer.text("[" + std::to_string(note.ordinal) + "] ", {});
      walkBlocks(*note.part, note.node, 0, true);
      writer.flush();
    }

    for (const auto *notePointer : noteQueue) {
      const auto &note = *notePointer;

      writer.paragraph(0, {});
      writer.text("[" + std::to_string(note.ordinal) + "] ", {});

      for (std::size_t reference = 0; reference < note.references; ++reference) {
        Span link;

        link.link = referenceTarget(note.key, reference);
        link.underline = true;
        writer.text(" [back " + std::to_string(reference + 1) + "]", link);
      }

      writer.flush();
    }

    if (std::ranges::any_of(document.anchors, [&](const auto &entry) {
          return entry.second >= document.blocks.size();
        })) {
      count(document.blocks.size(), "Too many DOCX blocks");
      document.blocks.emplace_back(Paragraph{});
    }

    resolveBookLinks(document);

    for (const auto &block : document.blocks) {
      if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
        for (const auto &span : paragraph->spans) {
          if (span.link.starts_with('#') && !document.anchors.contains(span.link)) {
            invalidDocx("DOCX internal hyperlink names a missing bookmark");
          }
        }
      }
    }

    if (document.blocks.empty()) {
      requireSize(1, limits.maxBlocks, "DOCX blocks");
      document.blocks.emplace_back(Paragraph{});
    }

    return std::move(document);
  }

private:
  OfficePackage &package;
  const Limits &limits;
  Document document;
  BlockWriter writer;
  std::vector<std::unique_ptr<OfficeXml>> owners;
  std::unordered_map<std::string, Part> parts;
  std::string mainPath;
  OfficeXml *styleXml{};
  std::unordered_map<std::string_view, Style> styles;
  std::string_view defaultParagraph;
  Span defaultRun;
  StyleProperties defaultProperties;
  std::unordered_map<std::int64_t, Numbering> numbering;
  std::unordered_map<std::string, Note> notes;
  std::vector<Note *> noteQueue;
  std::unordered_set<std::string> bookmarks;
  std::vector<bool> fields;
  std::size_t references{};
  std::size_t precedingCode{};
  std::size_t auxiliaryBytes{};

  void count(std::size_t current, std::string_view what) const {
    if (current >= limits.maxBlocks) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::string(what));
    }
  }

  OfficeXml &readXml(std::string_view path) {
    count(owners.size(), "Too many DOCX XML parts");

    auto xml = package.readXml(path);
    auto &reference = *xml;

    owners.push_back(std::move(xml));

    return reference;
  }

  Part &readPart(std::string path) {
    if (const auto found = parts.find(path); found != parts.end()) {
      return found->second;
    }

    count(parts.size(), "Too many DOCX parts");

    Part part;

    part.path = path;

    if (!path.empty()) {
      part.xml = &readXml(path);
    }

    const auto slash = path.rfind('/');
    const auto relationshipPath = path.empty()
                                    ? std::string("_rels/.rels")
                                    : (slash == std::string::npos ? std::string{} : path.substr(0, slash + 1)) +
                                        "_rels/" + path.substr(slash == std::string::npos ? 0 : slash + 1) + ".rels";

    if (package.contains(relationshipPath)) {
      auto &xml = readXml(relationshipPath);
      const auto root = xml.document.document_element();

      if (!xml.is(root, PACKAGE_REL, "Relationships")) {
        invalidDocx("Invalid DOCX relationships root");
      }

      for (const auto node : root.children()) {
        if (!xml.is(node, PACKAGE_REL, "Relationship")) {
          continue;
        }

        count(part.relationships.size(), "Too many DOCX relationships");

        const auto id = xml.attribute(node, {}, "Id");
        const auto type = xml.attribute(node, {}, "Type");
        const auto target = xml.attribute(node, {}, "Target");
        const auto mode = xml.attribute(node, {}, "TargetMode");

        if (id.empty() || type.empty() || target.empty() ||
            (!mode.empty() && mode != "Internal" && mode != "External") ||
            !part.relationships.emplace(id, Relationship{type, target, mode == "External"}).second) {
          invalidDocx("Invalid or duplicate DOCX relationship");
        }
      }
    } else if (path.empty()) {
      invalidDocx("DOCX package has no root relationships");
    }

    return parts.emplace(std::move(path), std::move(part)).first->second;
  }

  const Relationship *uniqueRelation(const Relationships &relationships, std::string_view type, bool required = false) {
    const Relationship *result{};

    for (const auto &[id, relationship] : relationships) {
      if (relationshipType(relationship.type, type)) {
        if (result) {
          invalidDocx("Duplicate DOCX relationship type");
        }

        result = &relationship;
      }
    }

    if (!result && required) {
      invalidDocx("Missing required DOCX relationship");
    }

    return result;
  }

  Part *relatedPart(Part &part, std::string_view type) {
    const auto *relationship = uniqueRelation(part.relationships, type);

    if (!relationship) {
      return nullptr;
    }

    if (relationship->external) {
      invalidDocx("DOCX structural XML part cannot be external");
    }

    return &readPart(package.resolve(part.path, relationship->target));
  }

  std::string coreText(pugi::xml_node node, std::size_t &metadataBytes) {
    std::string result;

    for (const auto child : node.children()) {
      if (child.type() != pugi::node_pcdata && child.type() != pugi::node_cdata) {
        continue;
      }

      const std::string_view value(child.value());

      if (value.size() > limits.maxTextParagraphBytes - result.size() ||
          value.size() > limits.maxExpandedBytes - metadataBytes) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DOCX core metadata exceeds the configured text limits");
      }

      result.append(value);
      metadataBytes += value.size();
    }

    return result;
  }

  void loadCoreProperties(Part &packageRoot) {
    const Relationship *core{};

    // Core properties use the package relationship namespace, independently
    // of the transitional/strict officeDocument relationship namespace.
    for (const auto &[id, relationship] : packageRoot.relationships) {
      if (relationship.type == CORE_REL) {
        if (core) {
          invalidDocx("Duplicate DOCX core-properties relationship");
        }

        core = &relationship;
      }
    }

    if (!core) {
      return;
    }

    if (core->external) {
      invalidDocx("DOCX core properties cannot be external");
    }

    const auto path = package.resolve({}, core->target);

    if (!package.contains(path)) {
      invalidDocx("DOCX core-properties part is missing");
    }

    auto &part = readPart(path);
    auto &xml = *part.xml;
    const auto root = xml.document.document_element();

    if (!xml.is(root, CORE_PROPERTIES, "coreProperties")) {
      invalidDocx("Invalid DOCX core-properties root");
    }

    std::size_t metadataBytes{};

    document.title = coreText(xml.child(root, DUBLIN_CORE, "title"), metadataBytes);
    document.author = coreText(xml.child(root, DUBLIN_CORE, "creator"), metadataBytes);
    document.language = declaredNaturalLanguage(xml.child(root, DUBLIN_CORE, "language").child_value());
  }

  void validateMainType() {
    auto &xml = readXml("[Content_Types].xml");
    const auto root = xml.document.document_element();

    if (!xml.is(root, CONTENT_TYPES, "Types")) {
      invalidDocx("Invalid DOCX content-types root");
    }

    std::string_view mainType;
    std::string_view defaultType;
    const auto dot = mainPath.rfind('.');
    const auto extension = dot == std::string::npos ? std::string_view{} : std::string_view(mainPath).substr(dot + 1);
    std::size_t entries{};

    for (const auto node : root.children()) {
      count(entries++, "Too many DOCX content-type entries");

      if (xml.is(node, CONTENT_TYPES, "Override")) {
        const auto name = xml.attribute(node, {}, "PartName");

        if (package.resolve({}, name) == mainPath) {
          if (!mainType.empty()) {
            invalidDocx("Duplicate DOCX main content type");
          }

          mainType = xml.attribute(node, {}, "ContentType");
        }
      } else if (xml.is(node, CONTENT_TYPES, "Default") && xml.attribute(node, {}, "Extension") == extension) {
        if (!defaultType.empty()) {
          invalidDocx("Duplicate DOCX main extension content type");
        }

        defaultType = xml.attribute(node, {}, "ContentType");
      }
    }

    if (mainType.empty()) {
      mainType = defaultType;
    }

    if (mainType != "application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml" &&
        mainType != "application/vnd.openxmlformats-officedocument.wordprocessingml.main+xml") {
      invalidDocx("Package main part is not a DOCX document");
    }
  }

  static std::optional<Alignment> alignment(std::string_view value) {
    if (value == "left" || value == "start") {
      return Alignment::LEFT;
    }

    if (value == "center") {
      return Alignment::CENTER;
    }

    if (value == "right" || value == "end") {
      return Alignment::RIGHT;
    }

    if (value == "both" || value == "distribute") {
      return Alignment::JUSTIFY;
    }

    return {};
  }

  static bool codeStyle(std::string_view name) {
    constexpr std::array<std::string_view, 6> NAMES = {"code",      "sourcecode",   "source code",
                                                       "codeblock", "preformatted", "verbatim"};
    std::string lowered;

    if (name.size() > 32) {
      return false;
    }

    for (const unsigned char ch : name) {
      lowered += ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch + 'a' - 'A') : static_cast<char>(ch);
    }

    return std::ranges::find(NAMES, lowered) != NAMES.end();
  }

  void paragraphProperties(const OfficeXml &xml, pugi::xml_node properties, StyleProperties &result) {
    // Convert paper twips to reflow proportions, without introducing a page-layout engine.
    constexpr double NOMINAL_TEXT_TWIPS = 9360;
    constexpr double NOMINAL_LINE_TWIPS = 240;
    constexpr double MAX_SPACING_ROWS = 32;
    const auto set = [&](pugi::xml_node node, std::string_view name, double scale, double minimum, double maximum,
                         double &value, bool &present) {
      const auto attribute = wordAttribute(xml, node, name);
      if (!attribute.empty()) {
        value = std::clamp(static_cast<double>(integer(attribute)) / scale, minimum, maximum);
        present = true;
      }
    };
    const auto indentation = wordChild(xml, properties, "ind");
    auto &geometry = result.geometry;
    set(indentation, "left", NOMINAL_TEXT_TWIPS, -1, 1, geometry.value.leftInset, geometry.present.leftInset);
    set(indentation, "start", NOMINAL_TEXT_TWIPS, -1, 1, geometry.value.leftInset, geometry.present.leftInset);
    set(indentation, "right", NOMINAL_TEXT_TWIPS, -1, 1, geometry.value.rightInset, geometry.present.rightInset);
    set(indentation, "end", NOMINAL_TEXT_TWIPS, -1, 1, geometry.value.rightInset, geometry.present.rightInset);
    set(indentation, "firstLine", NOMINAL_TEXT_TWIPS, -1, 1, geometry.value.firstLineIndent,
        geometry.present.firstLineIndent);
    if (!wordAttribute(xml, indentation, "hanging").empty()) {
      set(indentation, "hanging", -NOMINAL_TEXT_TWIPS, -1, 1, geometry.value.firstLineIndent,
          geometry.present.firstLineIndent);
    }
    const auto spacing = wordChild(xml, properties, "spacing");
    set(spacing, "before", NOMINAL_LINE_TWIPS, 0, MAX_SPACING_ROWS, geometry.value.spaceBefore,
        geometry.present.spaceBefore);
    set(spacing, "after", NOMINAL_LINE_TWIPS, 0, MAX_SPACING_ROWS, geometry.value.spaceAfter,
        geometry.present.spaceAfter);

    if (const auto justify = wordChild(xml, properties, "jc")) {
      result.alignment = alignment(wordAttribute(xml, justify, "val"));
    }

    if (const auto outline = wordChild(xml, properties, "outlineLvl")) {
      const auto level = integer(wordAttribute(xml, outline, "val"));

      if (level < 0 || level > 9) {
        invalidDocx("Invalid DOCX outline level");
      }

      result.heading = level < 9 ? static_cast<unsigned>(level + 1) : 0;
    }

    if (const auto number = wordChild(xml, properties, "numPr")) {
      if (const auto id = wordChild(xml, number, "numId")) {
        result.number = integer(wordAttribute(xml, id, "val"));
      }

      if (const auto level = wordChild(xml, number, "ilvl")) {
        const auto value = integer(wordAttribute(xml, level, "val"));

        if (value < 0 || value >= NUMBERING_LEVELS) {
          invalidDocx("Invalid DOCX list level");
        }

        result.level = static_cast<unsigned>(value);
      }
    }
  }

  void runProperties(const OfficeXml &xml, pugi::xml_node properties, Span &span, bool toggle = false) {
    if (const auto bold = wordChild(xml, properties, "b")) {
      const auto value = enabled(wordAttribute(xml, bold, "val"));

      span.bold = toggle ? span.bold != value : value;
    }

    if (const auto italic = wordChild(xml, properties, "i")) {
      const auto value = enabled(wordAttribute(xml, italic, "val"));

      span.italic = toggle ? span.italic != value : value;
    }

    if (const auto underline = wordChild(xml, properties, "u")) {
      const auto value = wordAttribute(xml, underline, "val");

      span.underline = value != "none" && value != "0" && value != "false";
    }
  }

  StyleProperties &resolveStyle(std::string_view id, unsigned depth = 0) {
    depthCheck(depth);

    auto &style = styles.at(id);

    if (style.state == StyleState::READY) {
      return style.effective;
    }

    if (style.state == StyleState::RESOLVING) {
      invalidDocx("Cyclic DOCX style inheritance");
    }

    style.state = StyleState::RESOLVING;

    const auto basedOn = wordAttribute(*styleXml, wordChild(*styleXml, style.node, "basedOn"), "val");

    if (const auto parent = styles.find(basedOn); parent != styles.end() && parent->second.type == style.type) {
      style.effective = resolveStyle(basedOn, depth + 1);
    }

    const auto properties = wordChild(*styleXml, style.node, "rPr");
    Span operation;

    operation.bold = style.effective.boldToggle;
    operation.italic = style.effective.italicToggle;
    runProperties(*styleXml, properties, operation, true);
    style.effective.boldToggle = operation.bold;
    style.effective.italicToggle = operation.italic;

    if (wordChild(*styleXml, properties, "u")) {
      style.effective.underline = operation.underline;
    }

    paragraphProperties(*styleXml, wordChild(*styleXml, style.node, "pPr"), style.effective);

    const auto name = wordAttribute(*styleXml, wordChild(*styleXml, style.node, "name"), "val");

    style.effective.code = style.effective.code || codeStyle(id) || codeStyle(name);

    if (!style.effective.heading && id.size() == 8 && id.starts_with("Heading") && id.back() >= '1' &&
        id.back() <= '9') {
      style.effective.heading = static_cast<unsigned>(id.back() - '0');
    }

    style.state = StyleState::READY;

    return style.effective;
  }

  void loadStyles(Part &part) {
    auto *stylePart = relatedPart(part, "/styles");

    if (!stylePart) {
      return;
    }

    styleXml = stylePart->xml;

    const auto root = styleXml->document.document_element();

    if (!word(*styleXml, root, "styles")) {
      invalidDocx("Invalid DOCX styles root");
    }

    const auto defaults = wordChild(*styleXml, root, "docDefaults");
    const auto runDefaults = wordChild(*styleXml, defaults, "rPrDefault");
    const auto paragraphDefaults = wordChild(*styleXml, defaults, "pPrDefault");

    runProperties(*styleXml, wordChild(*styleXml, runDefaults, "rPr"), defaultRun);
    paragraphProperties(*styleXml, wordChild(*styleXml, paragraphDefaults, "pPr"), defaultProperties);

    for (const auto node : root.children()) {
      if (!word(*styleXml, node, "style")) {
        continue;
      }

      count(styles.size(), "Too many DOCX styles");

      const auto id = wordAttribute(*styleXml, node, "styleId");
      const auto type = wordAttribute(*styleXml, node, "type");

      if (id.empty() || !styles.emplace(id, Style{node, type}).second) {
        invalidDocx("Invalid or duplicate DOCX style ID");
      }

      if (type == "paragraph" && enabled(wordAttribute(*styleXml, node, "default")) &&
          !wordAttribute(*styleXml, node, "default").empty()) {
        defaultParagraph = id;
      }
    }

    for (const auto &[id, style] : styles) {
      resolveStyle(id);
    }
  }

  NumberLevel readLevel(const OfficeXml &xml, pugi::xml_node node) {
    NumberLevel result;

    result.present = true;

    const auto format = wordAttribute(xml, wordChild(xml, node, "numFmt"), "val");

    result.bullet = format == "bullet";
    result.hidden = format == "none";

    if (const auto start = wordChild(xml, node, "start")) {
      const auto value = integer(wordAttribute(xml, start, "val"));

      if (value < 0) {
        invalidDocx("Negative DOCX list start");
      }

      result.start = static_cast<std::uint64_t>(value);
    }

    return result;
  }

  void loadNumbering(Part &part) {
    auto *numberPart = relatedPart(part, "/numbering");

    if (!numberPart) {
      return;
    }

    auto &xml = *numberPart->xml;
    const auto root = xml.document.document_element();

    if (!word(xml, root, "numbering")) {
      invalidDocx("Invalid DOCX numbering root");
    }

    std::unordered_map<std::int64_t, Levels> abstracts;

    for (const auto node : root.children()) {
      if (!word(xml, node, "abstractNum")) {
        continue;
      }

      count(abstracts.size(), "Too many DOCX abstract lists");

      Levels levels{};

      for (const auto level : node.children()) {
        if (!word(xml, level, "lvl")) {
          continue;
        }

        const auto index = integer(wordAttribute(xml, level, "ilvl"));

        if (index < 0 || index >= NUMBERING_LEVELS || levels[static_cast<std::size_t>(index)].present) {
          invalidDocx("Invalid or duplicate DOCX list level");
        }

        levels[static_cast<std::size_t>(index)] = readLevel(xml, level);
      }

      if (!abstracts.emplace(integer(wordAttribute(xml, node, "abstractNumId")), levels).second) {
        invalidDocx("Duplicate DOCX abstract list");
      }
    }

    for (const auto node : root.children()) {
      if (!word(xml, node, "num")) {
        continue;
      }

      count(numbering.size(), "Too many DOCX list instances");

      const auto abstractId = integer(wordAttribute(xml, wordChild(xml, node, "abstractNumId"), "val"));
      const auto found = abstracts.find(abstractId);

      if (found == abstracts.end()) {
        invalidDocx("DOCX list references a missing abstract list");
      }

      Numbering number;

      number.levels = found->second;

      for (const auto override : node.children()) {
        if (!word(xml, override, "lvlOverride")) {
          continue;
        }

        const auto index = integer(wordAttribute(xml, override, "ilvl"));

        if (index < 0 || index >= NUMBERING_LEVELS) {
          invalidDocx("Invalid DOCX list override level");
        }

        auto &level = number.levels[static_cast<std::size_t>(index)];

        if (const auto replacement = wordChild(xml, override, "lvl")) {
          level = readLevel(xml, replacement);
        }

        if (const auto start = wordChild(xml, override, "startOverride")) {
          const auto value = integer(wordAttribute(xml, start, "val"));

          if (value < 0) {
            invalidDocx("Negative DOCX list override start");
          }

          level.start = static_cast<std::uint64_t>(value);
        }
      }

      if (!numbering.emplace(integer(wordAttribute(xml, node, "numId")), number).second) {
        invalidDocx("Duplicate DOCX list instance");
      }
    }
  }

  void loadNotes(Part &part, bool endnotes) {
    auto *notePart = relatedPart(part, endnotes ? "/endnotes" : "/footnotes");

    if (!notePart) {
      return;
    }

    auto &xml = *notePart->xml;
    const auto root = xml.document.document_element();

    if (!word(xml, root, endnotes ? "endnotes" : "footnotes")) {
      invalidDocx("Invalid DOCX notes root");
    }

    for (const auto node : root.children()) {
      if (!word(xml, node, endnotes ? "endnote" : "footnote")) {
        continue;
      }

      const auto type = wordAttribute(xml, node, "type");
      const auto id = integer(wordAttribute(xml, node, "id"));

      if ((!type.empty() && type != "normal") || id < 0) {
        continue;
      }

      count(notes.size(), "Too many DOCX notes");

      auto key = std::string(endnotes ? "e:" : "f:") + std::to_string(id);
      Note note{notePart, node, key};

      if (!notes.emplace(std::move(key), std::move(note)).second) {
        invalidDocx("Duplicate DOCX note ID");
      }
    }
  }

  StyleProperties paragraphStyle(Part &part, pugi::xml_node paragraph) {
    const auto properties = wordChild(*part.xml, paragraph, "pPr");
    auto id = wordAttribute(*part.xml, wordChild(*part.xml, properties, "pStyle"), "val");
    StyleProperties result = defaultProperties;

    if (id.empty()) {
      id = defaultParagraph;
    }

    if (const auto found = styles.find(id); found != styles.end() && found->second.type == "paragraph") {
      const auto &style = found->second.effective;

      result.geometry.overlay(style.geometry);
      result.boldToggle = style.boldToggle;
      result.italicToggle = style.italicToggle;
      result.underline = style.underline;
      result.code = style.code;

      if (style.alignment) {
        result.alignment = style.alignment;
      }

      if (style.heading) {
        result.heading = style.heading;
      }

      if (style.number) {
        result.number = style.number;
        result.level = style.level;
      }
    }

    paragraphProperties(*part.xml, properties, result);

    return result;
  }

  static void applyStyle(const StyleProperties &properties, Span &span) {
    span.bold = span.bold != properties.boldToggle;
    span.italic = span.italic != properties.italicToggle;
    span.code = span.code || properties.code;

    if (properties.underline) {
      span.underline = *properties.underline;
    }
  }

  void listPrefix(const StyleProperties &properties) {
    if (!properties.number || *properties.number == 0) {
      return;
    }

    const auto found = numbering.find(*properties.number);

    if (found == numbering.end() || !found->second.levels[properties.level].present) {
      invalidDocx("DOCX paragraph references a missing list definition");
    }

    auto &number = found->second;
    const auto &level = number.levels[properties.level];

    if (level.hidden) {
      return;
    }

    if (!number.started[properties.level]) {
      number.started[properties.level] = true;
      number.next[properties.level] = level.start;
    }

    for (unsigned index = properties.level + 1; index < NUMBERING_LEVELS; ++index) {
      number.started[index] = false;
    }

    std::string prefix(properties.level * 2, ' ');

    if (level.bullet) {
      prefix += "- ";
    } else {
      if (number.next[properties.level] == std::numeric_limits<std::uint64_t>::max()) {
        invalidDocx("DOCX list counter overflow");
      }

      prefix += std::to_string(number.next[properties.level]++);
      prefix += ". ";
    }

    writer.text(prefix, {});
  }

  bool ignored(const OfficeXml &xml, pugi::xml_node node) const {
    constexpr std::array<std::string_view, 12> NAMES = {"del",      "moveFrom", "instrText", "delText",
                                                        "pPr",      "rPr",      "sectPr",    "object",
                                                        "altChunk", "sdtPr",    "sdtEndPr",  "commentRangeStart"};

    return std::ranges::any_of(NAMES, [&](std::string_view name) {
      return word(xml, node, name);
    });
  }

  pugi::xml_node alternate(const OfficeXml &xml, pugi::xml_node node) {
    const auto fallback = xml.child(node, MCE, "Fallback");

    return fallback ? fallback : xml.child(node, MCE, "Choice");
  }

  void collectTitle(Part &part, pugi::xml_node node, std::string &text, unsigned depth) {
    depthCheck(depth);

    auto &xml = *part.xml;

    if (ignored(xml, node)) {
      return;
    }

    if (xml.is(node, MCE, "AlternateContent")) {
      collectTitle(part, alternate(xml, node), text, depth + 1);

      return;
    }

    if (!contentContainer(xml, node)) {
      return;
    }

    std::string_view value;

    if (word(xml, node, "t")) {
      value = node.text().as_string();
    } else if (word(xml, node, "tab") || word(xml, node, "br") || word(xml, node, "cr")) {
      value = " ";
    }

    if (value.size() > limits.maxTextParagraphBytes - text.size()) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DOCX heading exceeds the paragraph limit");
    }

    text.append(value);

    for (const auto child : node.children()) {
      collectTitle(part, child, text, depth + 1);
    }
  }

  void paragraph(Part &part, pugi::xml_node node, unsigned depth, bool continuation = false) {
    depthCheck(depth);

    const auto properties = paragraphStyle(part, node);
    const auto heading = properties.heading.value_or(0);

    if (!continuation) {
      writer.flush();
    }

    writer.paragraph(heading, properties.alignment, properties.code, properties.geometry.value);
    writer.semantics(ParagraphRole::PROSE, properties.geometry.present);

    if (properties.code) {
      if (precedingCode == 0) {
        precedingCode = writer.nextCodeGroup();
      }

      writer.codeRegion(precedingCode, false, {});
    } else {
      precedingCode = 0;
    }

    if (heading != 0) {
      std::string title;

      collectTitle(part, node, title, 0);
      writer.contents(std::move(title), writer.generatedTarget(), heading - 1);
    }

    Span span = defaultRun;

    applyStyle(properties, span);
    listPrefix(properties);
    inlineWalk(part, node, span, properties, depth + 1);

    if (!continuation) {
      writer.flush();
    }
  }

  static std::string referenceTarget(std::string_view key, std::size_t reference) {
    return "reader:docx:ref:" + std::string(key) + ":" + std::to_string(reference);
  }

  void noteReference(Part &part, pugi::xml_node node, bool endnotes, Span span) {
    const auto id = integer(wordAttribute(*part.xml, node, "id"));
    const auto key = std::string(endnotes ? "e:" : "f:") + std::to_string(id);
    const auto found = notes.find(key);

    if (found == notes.end()) {
      invalidDocx("DOCX reference names a missing footnote/endnote");
    }

    count(references++, "Too many DOCX note references");

    auto &note = found->second;

    if (!note.queued) {
      count(noteQueue.size(), "Too many DOCX referenced notes");
      note.queued = true;
      note.ordinal = noteQueue.size() + 1;
      noteQueue.push_back(&note);
    }

    writer.anchor(referenceTarget(key, note.references++));
    span.link = "reader:docx:note:" + key;
    span.underline = true;
    writer.text("[" + std::to_string(note.ordinal) + "]", span);
  }

  Span hyperlink(Part &part, pugi::xml_node node, Span span) {
    auto anchor = wordAttribute(*part.xml, node, "anchor");
    const auto id = relationAttribute(*part.xml, node, "id");

    if (!id.empty()) {
      const auto found = part.relationships.find(id);

      if (found == part.relationships.end() || !relationshipType(found->second.type, "/hyperlink")) {
        invalidDocx("DOCX hyperlink relationship is missing or has the wrong type");
      }

      if (found->second.external) {
        return span;
      }

      const auto hash = found->second.target.find('#');

      if (hash != std::string_view::npos) {
        const auto path = found->second.target.substr(0, hash);

        if (!path.empty() && package.resolve(part.path, path) != mainPath) {
          return span;
        }

        anchor = found->second.target.substr(hash + 1);
      } else {
        return span;
      }
    }

    if (!anchor.empty()) {
      if (anchor.size() >= limits.maxExpandedBytes) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DOCX bookmark target exceeds the text limit");
      }

      span.link = "#" + std::string(anchor);
      span.underline = true;
    }

    return span;
  }

  void findDrawing(Part &part, pugi::xml_node node, std::vector<std::string_view> &ids, std::string_view &alternative,
                   unsigned depth) {
    depthCheck(depth);

    auto &xml = *part.xml;

    if (xml.is(node, MCE, "AlternateContent")) {
      findDrawing(part, alternate(xml, node), ids, alternative, depth + 1);

      return;
    }

    if (xml.is(node, WORD_DRAWING, "docPr") || xml.is(node, STRICT_WORD_DRAWING, "docPr")) {
      alternative = xml.attribute(node, {}, "descr");

      if (alternative.empty()) {
        alternative = xml.attribute(node, {}, "title");
      }
    }

    if (xml.is(node, DRAWING, "blip") || xml.is(node, STRICT_DRAWING, "blip") || xml.is(node, VML, "imagedata")) {
      const auto id =
        xml.is(node, VML, "imagedata") ? relationAttribute(xml, node, "id") : relationAttribute(xml, node, "embed");

      if (!id.empty()) {
        count(ids.size(), "Too many DOCX drawing images");
        ids.push_back(id);
      }
    }

    for (const auto child : node.children()) {
      findDrawing(part, child, ids, alternative, depth + 1);
    }
  }

  void drawing(Part &part, pugi::xml_node node, const StyleProperties &properties) {
    std::vector<std::string_view> ids;
    std::string_view alternative;

    findDrawing(part, node, ids, alternative, 0);

    for (const auto id : ids) {
      const auto found = part.relationships.find(id);

      if (found == part.relationships.end() || !relationshipType(found->second.type, "/image")) {
        invalidDocx("DOCX drawing references a missing image relationship");
      }

      if (found->second.external) {
        writer.text(alternative, {});

        continue;
      }

      const auto path = package.resolve(part.path, found->second.target);

      if (!package.contains(path)) {
        invalidDocx("DOCX drawing references a missing image part");
      }

      const auto mediaType = inferMediaType(path);

      if (mediaType == "application/octet-stream" || mediaType == "image/svg+xml") {
        writer.text(alternative, {});

        continue;
      }

      if (alternative.size() > limits.maxTextParagraphBytes) {
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DOCX image alternative exceeds the paragraph limit");
      }

      writer.image(path, std::string(alternative));
      writer.paragraph(properties.heading.value_or(0), properties.alignment, properties.code,
                       properties.geometry.value);
      writer.semantics(ParagraphRole::PROSE, properties.geometry.present);

      if (properties.code && precedingCode != 0) {
        writer.codeRegion(precedingCode, false, {});
      }
    }
  }

  Span copiedStyle(const Span &span) {
    if (span.link.size() > limits.maxExpandedBytes - auxiliaryBytes) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "DOCX nested inline styles exceed the auxiliary text limit");
    }

    auxiliaryBytes += span.link.size();

    return span;
  }

  void inlineWalk(Part &part, pugi::xml_node node, Span span, const StyleProperties &properties, unsigned depth) {
    depthCheck(depth);

    auto &xml = *part.xml;

    if (ignored(xml, node)) {
      return;
    }

    if (xml.is(node, MCE, "AlternateContent")) {
      inlineWalk(part, alternate(xml, node), std::move(span), properties, depth + 1);

      return;
    }

    if (!contentContainer(xml, node)) {
      return;
    }

    if (word(xml, node, "fldChar")) {
      const auto type = wordAttribute(xml, node, "fldCharType");

      if (type == "begin") {
        depthCheck(static_cast<unsigned>(fields.size() + 1));
        fields.push_back(false);
      } else if (type == "separate" && !fields.empty()) {
        fields.back() = true;
      } else if (type == "end" && !fields.empty()) {
        fields.pop_back();
      }

      return;
    }

    if (word(xml, node, "r")) {
      const auto run = wordChild(xml, node, "rPr");
      const auto id = wordAttribute(xml, wordChild(xml, run, "rStyle"), "val");

      if (const auto found = styles.find(id); found != styles.end() && found->second.type == "character") {
        applyStyle(found->second.effective, span);
      }

      runProperties(xml, run, span);
    } else if (word(xml, node, "hyperlink")) {
      span = hyperlink(part, node, std::move(span));
    } else if (word(xml, node, "bookmarkStart")) {
      const auto name = wordAttribute(xml, node, "name");

      if (name.empty() || name.size() >= limits.maxExpandedBytes) {
        invalidDocx("Invalid DOCX bookmark name");
      }

      count(bookmarks.size(), "Too many DOCX bookmarks");

      auto target = "#" + std::string(name);

      if (!bookmarks.insert(target).second) {
        invalidDocx("Duplicate DOCX bookmark name");
      }

      writer.anchor(std::move(target));
    } else if (word(xml, node, "t")) {
      if (std::ranges::all_of(fields, [](bool result) {
            return result;
          })) {
        writer.text(node.text().as_string(), span);
      }

      return;
    } else if (word(xml, node, "tab")) {
      writer.text(properties.code ? "\t" : " ", span);

      return;
    } else if (word(xml, node, "br") || word(xml, node, "cr")) {
      if (properties.code) {
        writer.text("\n", span);
      } else {
        writer.flush();
        writer.paragraph(properties.heading.value_or(0), properties.alignment, false, properties.geometry.value);
        writer.semantics(ParagraphRole::PROSE, properties.geometry.present);
      }

      return;
    } else if (word(xml, node, "footnoteReference") || word(xml, node, "endnoteReference")) {
      noteReference(part, node, word(xml, node, "endnoteReference"), std::move(span));

      return;
    } else if (word(xml, node, "drawing") || word(xml, node, "pict")) {
      drawing(part, node, properties);

      return;
    } else if (word(xml, node, "noBreakHyphen")) {
      writer.text("\xe2\x80\x91", span);

      return;
    }

    for (const auto child : node.children()) {
      inlineWalk(part, child, copiedStyle(span), properties, depth + 1);
    }
  }

  void table(Part &part, pugi::xml_node node, unsigned depth) {
    depthCheck(depth);

    auto &xml = *part.xml;

    for (const auto row : node.children()) {
      if (!word(xml, row, "tr")) {
        continue;
      }

      writer.flush();

      bool firstCell = true;

      for (const auto cell : row.children()) {
        if (!word(xml, cell, "tc")) {
          continue;
        }

        if (!firstCell) {
          writer.text(" | ", {});
        }

        firstCell = false;

        bool firstParagraph = true;

        for (const auto child : cell.children()) {
          if (word(xml, child, "p")) {
            if (!firstParagraph) {
              writer.text(" / ", {});
            }

            firstParagraph = false;
            paragraph(part, child, depth + 1, true);
          } else if (word(xml, child, "tbl")) {
            table(part, child, depth + 1);
          }
        }
      }

      writer.flush();
    }
  }

  void walkBlocks(Part &part, pugi::xml_node node, unsigned depth, bool notePrefix = false) {
    depthCheck(depth);

    for (const auto child : node.children()) {
      if (word(*part.xml, child, "p")) {
        paragraph(part, child, depth + 1, notePrefix);
        notePrefix = false;
      } else if (word(*part.xml, child, "tbl")) {
        table(part, child, depth + 1);
        notePrefix = false;
      } else if (part.xml->is(child, MCE, "AlternateContent")) {
        walkBlocks(part, alternate(*part.xml, child), depth + 1);
      } else if (!ignored(*part.xml, child) && contentContainer(*part.xml, child)) {
        walkBlocks(part, child, depth + 1);
      }
    }
  }
};
} // namespace

Document loadDocx(OfficePackage &package, const Limits &limits) {
  return Docx(package, limits).load();
}
} // namespace reader::formats
