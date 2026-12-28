// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../syntax/registry.hpp"
#include "code_regions.hpp"
#include "internal.hpp"
#include "markup_node.hpp"
#include "markup_styles.hpp"
#include "reader/syntax.hpp"
#include "xhtml.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <lexbor/dom/interfaces/text.h>
#include <lexbor/html/html.h>
#include <memory>

namespace reader::formats {
namespace {
constexpr unsigned MAX_NESTING = 256;
constexpr std::size_t MAX_CODE_LANGUAGE_BYTES = 128;
constexpr std::size_t MAX_MONOSPACE_PROBE_BYTES = 16 * 1024;
constexpr std::size_t MAX_MONOSPACE_SOURCE_BYTES = 4 * 1024 * 1024;

void consumeWork(std::size_t *remaining, std::size_t count) {
  if (!remaining) {
    return;
  }

  if (count > *remaining) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Markup shared work limit exceeded");
  }

  *remaining -= count;
}

bool whitespace(char value) {
  return value == ' ' || value == '\t' || value == '\r' || value == '\n' || value == '\f';
}

std::string canonicalPath(std::string_view path) {
  std::string result;

  for (const auto ch : path) {
    if (ch == '%')
      result += "%25";
    else if (ch == '#')
      result += "%23";
    else if (ch == '?')
      result += "%3F";
    else
      result += ch;
  }

  return result;
}

std::optional<Alignment> alignment(std::string_view value) {
  if (value == "left")
    return Alignment::LEFT;
  if (value == "center")
    return Alignment::CENTER;
  if (value == "right")
    return Alignment::RIGHT;
  if (value == "justify")
    return Alignment::JUSTIFY;

  return {};
}

bool blockTag(std::string_view name) {
  return name == "p" || name == "div" || name == "section" || name == "li" || name == "blockquote" || name == "v" ||
         name == "subtitle" || name == "title" || name == "empty-line" || name == "tr" || name == "h1" ||
         name == "h2" || name == "h3" || name == "h4" || name == "h5" || name == "h6";
}

unsigned headingLevel(std::string_view name) {
  if (name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6') {
    return static_cast<unsigned>(name[1] - '0');
  }

  return name == "title" || name == "subtitle" ? 1 : 0;
}

Span applyStyle(Span style, std::string_view name) {
  style.bold = style.bold || name == "strong" || name == "b";
  style.italic = style.italic || name == "emphasis" || name == "em" || name == "i";
  style.underline = style.underline || name == "u";
  style.code = style.code || name == "code" || name == "tt";

  return style;
}

std::string_view htmlAttributeView(MarkupNode node, std::string_view name) {
  return node.attribute(name);
}

std::string htmlAttribute(MarkupNode node, std::string_view name) {
  return std::string(htmlAttributeView(node, name));
}

struct CodeRegion {
  std::size_t group{};
  bool candidate{};
  std::string language;
  bool preserveWhitespace{};
  bool fromStyles{};
};

struct MarkupPresentation {
  bool semanticPreformatted{};
  StyleWhiteSpace whiteSpace{StyleWhiteSpace::NORMAL};
  bool monospace{};
  std::optional<double> firstLineIndent;
  ParagraphRole role{ParagraphRole::AUTO};
  bool proseBlocked{};
  std::string_view naturalLanguage;
};

struct PreparedMarkup {
  PreparedStyles styles;
  InferredCodeRegions inferred;
  const syntax::LanguageRecord *language{};
  std::size_t remainingSourceBytes{MAX_MONOSPACE_SOURCE_BYTES};
  bool fragmentLinksOnly{};
  const ResolveLink *link{};
  std::size_t *sharedWorkRemaining{};
};

PreparedMarkup prepareMarkup(MarkupNode root, MarkupNode body, BlockWriter &writer, const MarkupOptions &options) {
  PreparedMarkup prepared;

  prepared.styles = prepareMarkupStyles(root, body, options);
  prepared.language = syntax::findLanguage(options.bookLanguage);
  prepared.fragmentLinksOnly = options.fragmentLinksOnly;
  prepared.link = &options.link;
  prepared.sharedWorkRemaining = options.sharedWorkRemaining;

  if (options.inferRubyParagraphs) {
    prepared.inferred = inferRubyParagraphRegions(body, writer);
  }

  return prepared;
}

std::string_view htmlName(MarkupNode node) {
  return node.name();
}

bool hasClass(std::string_view classes, std::string_view wanted) {
  while (!classes.empty()) {
    const auto begin = classes.find_first_not_of(" \t\r\n\f");

    if (begin == std::string_view::npos) {
      return false;
    }

    classes.remove_prefix(begin);

    const auto end = classes.find_first_of(" \t\r\n\f");

    if (classes.substr(0, end) == wanted) {
      return true;
    }

    if (end == std::string_view::npos) {
      return false;
    }

    classes.remove_prefix(end);
  }

  return false;
}

std::string_view codeAttribute(MarkupNode node, const char *name) {
  return htmlAttributeView(node, name);
}

std::string_view codeAttribute(pugi::xml_node node, const char *name) {
  return node.attribute(name).value();
}

template <class Node> std::string codeLanguage(Node node, std::string_view name, bool inheritedLanguage) {
  for (const auto *attribute : {"data-code-language", "data-language", "data-lang"}) {
    const auto value = codeAttribute(node, attribute);

    if (!value.empty() && value.size() <= MAX_CODE_LANGUAGE_BYTES) {
      return std::string(value);
    }
  }

  const auto classes = codeAttribute(node, "class");
  // Pygments uses short classes such as go (output) and c (comment). They
  // must not override an enclosing PRE's explicit programming language.
  const bool allowBareLanguage =
    name == "pre" || hasClass(classes, "sourceCode") ||
    (name == "code" && !inheritedLanguage && authoredCodeToken(classes) == CodeToken::NONE);
  std::string_view remaining = classes;

  while (!remaining.empty()) {
    const auto begin = remaining.find_first_not_of(" \t\r\n\f");

    if (begin == std::string_view::npos) {
      break;
    }

    remaining.remove_prefix(begin);

    const auto end = remaining.find_first_of(" \t\r\n\f");
    const auto item = remaining.substr(0, end);

    for (const auto prefix : {std::string_view("language-"), std::string_view("lang-")}) {
      if (item.starts_with(prefix) && item.size() > prefix.size() &&
          item.size() - prefix.size() <= MAX_CODE_LANGUAGE_BYTES) {
        return std::string(item.substr(prefix.size()));
      }
    }

    constexpr std::string_view CODE_SUFFIX = "_code";

    if (allowBareLanguage && item.ends_with(CODE_SUFFIX)) {
      const auto language = item.substr(0, item.size() - CODE_SUFFIX.size());

      if (!language.empty() && language.size() <= MAX_CODE_LANGUAGE_BYTES && !canonicalCodeLanguage(language).empty()) {
        return std::string(language);
      }
    }

    if (item.size() <= MAX_CODE_LANGUAGE_BYTES && allowBareLanguage && !canonicalCodeLanguage(item).empty()) {
      return std::string(item);
    }

    if (end == std::string_view::npos) {
      break;
    }

    remaining.remove_prefix(end);
  }

  return {};
}

bool onlyCodeChildren(MarkupNode node) {
  bool found{};

  for (auto child = node.firstChild(); child; child = child.nextSibling()) {
    if (child.isText()) {
      const auto text = child.text();

      if (std::ranges::all_of(text, whitespace)) {
        continue;
      }

      return false;
    }

    const auto name = htmlName(child);

    if ((name == "a" || name == "span") && !child.firstChild()) {
      continue;
    }

    if ((name != "code" && name != "tt") || found) {
      return false;
    }

    found = true;
  }

  return found;
}

pugi::xml_node standaloneXmlCode(pugi::xml_node paragraph) {
  pugi::xml_node code;

  for (auto child : paragraph.children()) {
    if (child.type() == pugi::node_pcdata || child.type() == pugi::node_cdata) {
      if (!std::ranges::all_of(std::string_view(child.value()), whitespace)) {
        return {};
      }

      continue;
    }

    if (child.type() != pugi::node_element) {
      continue;
    }

    if (localName(child.name()) != "code" || code) {
      return {};
    }

    code = child;
  }

  return code;
}

bool multilineTeletype(MarkupNode node) {
  // TT is a font hint, not a block marker. Only offer a multi-line region that
  // starts with TT/CODE to the detector; prose with an inline TT stays prose.
  bool startsWithCode{};

  for (auto child = node.firstChild(); child; child = child.nextSibling()) {
    if (child.isText()) {
      const auto text = child.text();

      if (std::ranges::all_of(text, whitespace)) {
        continue;
      }

      return false;
    }

    const auto name = htmlName(child);

    if ((name == "a" || name == "span") && !child.firstChild()) {
      continue;
    }

    startsWithCode = name == "tt" || name == "code";

    break;
  }

  if (!startsWithCode) {
    return false;
  }

  unsigned breaks{};

  auto current = node.firstChild();

  while (current) {
    if (htmlName(current) == "br" && ++breaks >= 2) {
      return true;
    }

    if (current.firstChild()) {
      current = current.firstChild();

      continue;
    }

    while (current != node && !current.nextSibling()) {
      current = current.parent();
    }

    if (current == node) {
      break;
    }

    current = current.nextSibling();
  }

  return false;
}

bool codeProbeText(MarkupNode node, std::string &text, std::size_t cap, unsigned depth = 0) {
  if (depth > MAX_NESTING) {
    return false;
  }

  if (node.isText()) {
    if (node.text().size() > cap - text.size()) {
      return false;
    }

    text += node.text();

    return true;
  }

  if (!node.isSemanticElement()) {
    return false;
  }

  const auto name = node.name();

  if (name == "img" || name == "image" || (name == "a" && !node.attribute("href").empty()) ||
      (depth != 0 && (blockTag(name) || name == "pre"))) {
    return false;
  }

  if (name == "br") {
    if (text.size() == cap) {
      return false;
    }

    text += '\n';
  }

  for (auto child = node.firstChild(); child; child = child.nextSibling()) {
    if (!codeProbeText(child, text, cap, depth + 1)) {
      return false;
    }
  }

  return true;
}

bool monospaceCode(MarkupNode node, PreparedMarkup &prepared) {
  if (prepared.remainingSourceBytes == 0) {
    return false;
  }

  const auto cap = std::min(MAX_MONOSPACE_PROBE_BYTES, prepared.remainingSourceBytes);
  std::string probe;
  const bool complete = codeProbeText(node, probe, cap);

  prepared.remainingSourceBytes -= complete ? probe.size() : std::min(cap, probe.size() + 1);

  if (!complete || probe.empty()) {
    return false;
  }

  const auto selected = syntax::detectLanguage(probe, {}, true, prepared.language);

  return selected.strong && selected.language && selected.language->name != "plain";
}

void appendHtmlNode(MarkupNode node, BlockWriter &writer, const ResolveImage &image, Span style, unsigned depth,
                    std::string_view base, PreparedMarkup &prepared, MarkupPresentation presentation = {},
                    CodeRegion region = {}) {
  requireSize(depth, MAX_NESTING, "HTML nesting");
  consumeWork(prepared.sharedWorkRemaining, 1);

  if (node.isText()) {
    const auto text = node.text();

    const bool preserve = presentation.semanticPreformatted || region.preserveWhitespace ||
                          presentation.whiteSpace != StyleWhiteSpace::NORMAL;

    if (preserve && !text.empty()) {
      writer.preserveWhitespace();
    }

    writer.codeRegion(region.group, region.candidate, region.language);
    writer.text(text, style);

    return;
  }

  const auto name = htmlName(node);

  if (name == "script" || name == "style" || name == "head" || name == "noscript") {
    return;
  }

  const bool insideSemanticPre = presentation.semanticPreformatted;

  if (node.hasAttribute("xml:lang")) {
    presentation.naturalLanguage = htmlAttributeView(node, "xml:lang");
  } else if (node.hasAttribute("lang")) {
    presentation.naturalLanguage = htmlAttributeView(node, "lang");
  }

  presentation.proseBlocked = presentation.proseBlocked || name == "li" || name == "blockquote" || name == "table";
  const auto semanticType = htmlAttributeView(node, "epub:type");
  if (name == "figcaption") {
    presentation.role = ParagraphRole::CAPTION;
  } else if (hasClass(semanticType, "z3998:poem") || hasClass(semanticType, "z3998:verse") ||
             htmlAttributeView(node, "data-type") == "verse") {
    presentation.role = ParagraphRole::VERSE;
  }

  const auto specified = prepared.styles.find(node.identity());

  if (specified != prepared.styles.end() && specified->second.monospace) {
    presentation.monospace = *specified->second.monospace;
  }

  if (specified != prepared.styles.end() && specified->second.firstLineIndent)
    presentation.firstLineIndent = *specified->second.firstLineIndent;

  const bool whitespaceContainer = name == "body" || name == "pre" || blockTag(name);

  if (whitespaceContainer) {
    const auto found = prepared.styles.find(node.identity());

    if (found != prepared.styles.end() && found->second.whiteSpace) {
      presentation.whiteSpace = *found->second.whiteSpace;

      if (presentation.whiteSpace == StyleWhiteSpace::NORMAL && region.fromStyles &&
          !presentation.semanticPreformatted) {
        region = {};
      }
    }
  }

  presentation.semanticPreformatted = presentation.semanticPreformatted || name == "pre";

  if (node.isSemanticElement()) {
    const auto inferred = prepared.inferred.find(node.identity());

    if (region.group == 0 && inferred != prepared.inferred.end()) {
      region.group = inferred->second;
      region.candidate = true;
      region.preserveWhitespace = true;
    }

    auto language = codeLanguage(node, name, !region.language.empty());

    if (!language.empty()) {
      region.language = std::move(language);
    }

    const auto classes = htmlAttributeView(node, "class");

    const bool blockContainer =
      name == "div" || name == "p" || name == "section" || name == "blockquote" || name == "td" || name == "li";
    const bool explicitBlock =
      name == "pre" || (blockContainer && (hasClass(classes, "programlisting") || hasClass(classes, "sourceCode") ||
                                           htmlAttribute(node, "data-type") == "programlisting"));
    const bool candidate = name == "p" && (multilineTeletype(node) || onlyCodeChildren(node));

    const bool styledPre = blockContainer && presentation.whiteSpace != StyleWhiteSpace::NORMAL;
    const bool confirmedMonospace =
      region.group == 0 && blockContainer && presentation.monospace && monospaceCode(node, prepared);

    if (region.group == 0 && (explicitBlock || candidate || styledPre || confirmedMonospace)) {
      region.group = writer.nextCodeGroup();
      region.candidate = !explicitBlock;
      region.fromStyles = (styledPre || confirmedMonospace) && !explicitBlock && !candidate;
      region.preserveWhitespace = confirmedMonospace;
    }
  }

  const bool preserve = presentation.semanticPreformatted || region.preserveWhitespace ||
                        presentation.whiteSpace != StyleWhiteSpace::NORMAL;
  const bool startsBlock = !insideSemanticPre && (blockTag(name) || name == "pre");

  if (startsBlock) {
    writer.flush();
    // CSS containers may contain only child blocks; do not invent a blank row.
    // Literal text enables whitespace preservation when it is actually emitted.
    ParagraphGeometry geometry{.firstLineIndent = presentation.firstLineIndent.value_or(0)};
    ParagraphGeometryPresence authored{.firstLineIndent = presentation.firstLineIndent.has_value()};

    if (specified != prepared.styles.end()) {
      geometry.leftInset = specified->second.leftInset.value_or(0);
      geometry.rightInset = specified->second.rightInset.value_or(0);
      authored.leftInset = specified->second.leftInset.has_value();
      authored.rightInset = specified->second.rightInset.has_value();
      geometry.spaceBefore = specified->second.spaceBefore.value_or(0);
      geometry.spaceAfter = specified->second.spaceAfter.value_or(0);
      authored.spaceBefore = specified->second.spaceBefore.has_value();
      authored.spaceAfter = specified->second.spaceAfter.has_value();
    }

    writer.paragraph(headingLevel(name), alignment(htmlAttribute(node, "align")),
                     name == "pre" || region.preserveWhitespace, geometry, true);
    writer.semantics(presentation.role == ParagraphRole::AUTO && name == "p" && !presentation.proseBlocked
                       ? ParagraphRole::PROSE
                       : presentation.role,
                     authored, presentation.naturalLanguage);
    writer.codeRegion(region.group, region.candidate, region.language);
  }

  // Captions retain their role without introducing new canonical block boundaries.
  if (name == "figcaption" && !startsBlock) {
    writer.semantics(ParagraphRole::CAPTION, {}, presentation.naturalLanguage);
  }

  if (node.isSemanticElement()) {
    auto id = htmlAttribute(node, "id");

    if (id.empty() && name == "a")
      id = htmlAttribute(node, "name");

    if (!id.empty())
      writer.anchor(canonicalPath(base) + "#" + id);

    if (headingLevel(name) != 0 && name != "title") {
      const auto target = id.empty() ? writer.generatedTarget() : canonicalPath(base) + "#" + id;
      const auto caption = node.textContent();

      if (!caption.empty()) {
        writer.contents(caption, target, headingLevel(name) - 1);
      }
    }

    if (name == "a") {
      const auto href = htmlAttribute(node, "href");

      style.underline = style.underline || !href.empty();
      if (!prepared.fragmentLinksOnly || href.starts_with('#')) {
        style.link = *prepared.link ? (*prepared.link)(href) : internalTarget(base, href);
      } else {
        style.link.clear();
      }
    }
  }

  if (name == "img" || name == "image") {
    auto uri = htmlAttribute(node, "src");

    if (uri.empty())
      uri = htmlAttribute(node, "href");
    if (uri.empty())
      uri = htmlAttribute(node, "xlink:href");

    writer.inlineImage(image(uri), htmlAttribute(node, "alt"));
  } else if (name == "br") {
    if (preserve) {
      writer.preserveWhitespace();
      writer.codeRegion(region.group, region.candidate, region.language);
      writer.text("\n", style);
    } else {
      writer.lineBreak();
    }
  } else {
    auto nextStyle = applyStyle(std::move(style), name);
    const auto token = node.isSemanticElement() ? authoredCodeToken(htmlAttributeView(node, "class")) : CodeToken::NONE;

    if (token != CodeToken::NONE && (nextStyle.code || region.group != 0)) {
      nextStyle.authoredToken = token;
      nextStyle.token = token;
    }

    for (auto child = node.firstChild(); child; child = child.nextSibling()) {
      consumeWork(prepared.sharedWorkRemaining, nextStyle.link.size());
      consumeWork(prepared.sharedWorkRemaining, region.language.size());
      appendHtmlNode(child, writer, image, nextStyle, depth + 1, base, prepared, presentation, region);
    }
  }

  if (startsBlock)
    writer.flush();
}
} // namespace

std::string_view declaredNaturalLanguage(std::string_view language) noexcept {
  if (language.size() > MAX_DECLARED_LANGUAGE_BYTES) {
    return {};
  }
  const auto first = language.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) {
    return {};
  }
  language = language.substr(first, language.find_last_not_of(" \t\r\n") - first + 1);
  std::size_t subtagBytes{};
  bool primary = true;
  for (const unsigned char ch : language) {
    if (ch == '-') {
      if (subtagBytes == 0)
        return {};
      primary = false;
      subtagBytes = 0;
    } else {
      const bool letter = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
      const bool digit = ch >= '0' && ch <= '9';
      constexpr std::size_t MAX_SUBTAG_BYTES = 8;
      if ((!letter && (primary || !digit)) || ++subtagBytes > MAX_SUBTAG_BYTES)
        return {};
    }
  }
  return subtagBytes == 0 ? std::string_view{} : language;
}

void requireSize(std::size_t size, std::size_t limit, std::string_view what) {
  if (size > limit) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::string(what) + " exceeds the configured limit");
  }
}

Bytes readFile(const std::filesystem::path &path, const Limits &limits) {
  std::ifstream file(path, std::ios::binary | std::ios::ate);

  if (!file)
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot open the local book");

  const auto end = file.tellg();

  if (end < 0)
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot determine book size");

  requireSize(static_cast<std::size_t>(end), limits.maxFileBytes, "Book file");

  Bytes bytes(static_cast<std::size_t>(end));

  file.seekg(0);

  if (!bytes.empty() &&
      !file.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot read the complete book");
  }

  return bytes;
}

std::string localName(std::string_view name) {
  const auto colon = name.rfind(':');

  return std::string(name.substr(colon == std::string_view::npos ? 0 : colon + 1));
}

pugi::xml_node child(pugi::xml_node node, std::string_view name) {
  for (auto candidate : node.children()) {
    if (localName(candidate.name()) == name)
      return candidate;
  }

  return {};
}

pugi::xml_node descendant(pugi::xml_node node, std::string_view name) {
  auto current = node.first_child();

  while (current) {
    if (localName(current.name()) == name)
      return current;
    if (current.first_child()) {
      current = current.first_child();

      continue;
    }

    while (current != node && !current.next_sibling())
      current = current.parent();
    if (current == node)
      break;
    current = current.next_sibling();
  }

  return {};
}

std::string nodeText(pugi::xml_node node) {
  std::string result;
  auto current = node.first_child();

  while (current) {
    // Metadata and captions retain parse_default whitespace semantics. Literal
    // CODE text is consumed separately by appendXml, including whitespace-only nodes.
    const bool content =
      current.type() == pugi::node_pcdata && !std::ranges::all_of(std::string_view(current.value()), whitespace);
    if (content || current.type() == pugi::node_cdata)
      result += current.value();
    if (current.first_child()) {
      current = current.first_child();

      continue;
    }

    while (current != node && !current.next_sibling())
      current = current.parent();
    if (current == node)
      break;
    current = current.next_sibling();
  }

  return result;
}

void parseXml(pugi::xml_document &xml, std::span<const std::uint8_t> bytes, unsigned options) {
  const auto parsed = xml.load_buffer(bytes.data(), bytes.size(), options);

  if (!parsed) {
    if (parsed.status == pugi::status_out_of_memory)
      throw std::bad_alloc{};

    throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::string("Invalid XML: ") + parsed.description());
  }
}

std::string resolvePath(std::string_view base, std::string_view uri) {
  const auto fragment = uri.find_first_of("?#");

  uri = uri.substr(0, fragment);

  std::string decoded;

  for (std::size_t index = 0; index < uri.size(); ++index) {
    auto value = static_cast<unsigned char>(uri[index]);

    if (value == '%') {
      const auto hex = [](char ch) -> int {
        if (ch >= '0' && ch <= '9')
          return ch - '0';
        if (ch >= 'a' && ch <= 'f')
          return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F')
          return ch - 'A' + 10;

        return -1;
      };

      if (index + 2 >= uri.size() || hex(uri[index + 1]) < 0 || hex(uri[index + 2]) < 0) {
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid percent escape in local resource URI");
      }

      value = static_cast<unsigned char>(hex(uri[index + 1]) * 16 + hex(uri[index + 2]));
      index += 2;
    }

    if (value < 32 || value == 127 || value == '\\' || value == ':') {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "External or invalid local resource URI");
    }

    decoded += static_cast<char>(value);
  }

  if (decoded.empty() || decoded.front() == '/') {
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Resource URI must name a relative local file");
  }

  std::string combined(base);
  const auto slash = combined.rfind('/');

  combined.resize(slash == std::string::npos ? 0 : slash + 1);
  combined += decoded;

  std::vector<std::string_view> parts;
  std::string_view remaining(combined);

  while (!remaining.empty()) {
    const auto separator = remaining.find('/');
    const auto part = remaining.substr(0, separator);

    if (part == "..") {
      if (parts.empty())
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Resource URI escapes the archive");
      parts.pop_back();
    } else if (!part.empty() && part != ".") {
      parts.push_back(part);
    }

    if (separator == std::string_view::npos)
      break;
    remaining.remove_prefix(separator + 1);
  }

  std::string result;

  for (const auto part : parts) {
    if (!result.empty())
      result += '/';
    result += part;
  }

  if (result.empty())
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Empty local resource URI");

  return result;
}

std::string inferMediaType(std::string_view name) {
  const auto dot = name.rfind('.');
  std::string extension(name.substr(dot == std::string_view::npos ? name.size() : dot));

  std::ranges::transform(extension, extension.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });

  if (extension == ".png")
    return "image/png";
  if (extension == ".jpg" || extension == ".jpeg")
    return "image/jpeg";
  if (extension == ".gif")
    return "image/gif";
  if (extension == ".bmp")
    return "image/bmp";
  if (extension == ".svg")
    return "image/svg+xml";

  return "application/octet-stream";
}

std::string internalTarget(std::string_view base, std::string_view uri) {
  if (uri.empty() || uri.starts_with("//"))
    return {};

  const auto hash = uri.find('#');
  auto path = uri.substr(0, hash);

  path = path.substr(0, path.find('?'));

  // Preserve only book-local navigation. The reader never launches external URIs.
  if (path.find(':') != std::string_view::npos)
    return {};

  std::string target = canonicalPath(path.empty() ? std::string(base) : resolvePath(base, path));

  if (hash == std::string_view::npos)
    return target;

  const auto fragment = uri.substr(hash + 1);

  if (std::ranges::any_of(fragment, [](unsigned char ch) {
        return ch < 32 || ch == 127;
      })) {
    return {};
  }

  // Preserve the URI spelling until every target document has supplied its IDs.
  // HTML navigation checks an exact authored ID before percent-decoding.
  if (!fragment.empty()) {
    target += "#";
    target += fragment;
  }

  return target;
}

std::string targetDocumentPath(std::string_view target) {
  // A canonical key escapes path delimiters before appending the fragment.
  // Decode the member path exactly once, only when looking it up in an archive.
  return resolvePath({}, target.substr(0, target.find('#')));
}

void appendNcx(pugi::xml_node navMap, Document &document, std::string_view base, const Limits &limits, unsigned depth) {
  requireSize(depth, MAX_NESTING, "Navigation nesting");

  for (auto point : navMap.children()) {
    if (localName(point.name()) != "navPoint")
      continue;

    const auto target = internalTarget(base, child(point, "content").attribute("src").value());
    const auto title = nodeText(child(point, "navLabel"));

    if (!target.empty() && !title.empty()) {
      if (document.contents.size() >= limits.maxBlocks)
        throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Contents entries exceed the configured limit");
      document.contents.push_back({title, target, depth});
    }

    appendNcx(point, document, base, limits, depth + 1);
  }
}

namespace {
void resolveFragmentTarget(std::string &target, const Document &document) {
  if (target.empty() || document.anchors.contains(target)) {
    return;
  }

  const auto hash = target.find('#');

  if (hash == std::string::npos || target.find('%', hash) == std::string::npos) {
    return;
  }

  const std::string_view fragment(target.data() + hash + 1, target.size() - hash - 1);
  std::string decoded;
  const auto hex = [](char ch) -> int {
    if (ch >= '0' && ch <= '9') {
      return ch - '0';
    }

    if (ch >= 'a' && ch <= 'f') {
      return ch - 'a' + 10;
    }

    if (ch >= 'A' && ch <= 'F') {
      return ch - 'A' + 10;
    }

    return -1;
  };

  decoded.reserve(fragment.size());

  for (std::size_t index = 0; index < fragment.size(); ++index) {
    auto value = static_cast<unsigned char>(fragment[index]);

    // Invalid percent escapes remain literal, as in URL percent-decoding.
    if (value == '%' && index + 2 < fragment.size() && hex(fragment[index + 1]) >= 0 && hex(fragment[index + 2]) >= 0) {
      value = static_cast<unsigned char>(hex(fragment[index + 1]) * 16 + hex(fragment[index + 2]));
      index += 2;
    }

    if (value < 32 || value == 127) {
      target.clear();

      return;
    }

    decoded += static_cast<char>(value);
  }

  auto candidate = target.substr(0, hash + 1) + decoded;

  if (document.anchors.contains(candidate)) {
    target = std::move(candidate);
  }
}
} // namespace

void resolveBookLinks(Document &document) {
  for (auto &block : document.blocks) {
    if (auto *paragraph = std::get_if<Paragraph>(&block)) {
      for (auto &span : paragraph->spans) {
        resolveFragmentTarget(span.link, document);
      }
    }
  }
}

void retainResolvedContents(Document &document) {
  std::erase_if(document.anchors, [&](const auto &item) {
    return item.second >= document.blocks.size();
  });
  for (auto &entry : document.contents) {
    resolveFragmentTarget(entry.target, document);
  }

  std::erase_if(document.contents, [&](const auto &entry) {
    return !document.anchors.contains(entry.target);
  });
}

BlockWriter::BlockWriter(Document &document, const Limits &limits) : document(document), limits(limits) {
}

BlockWriter::BlockWriter(Document &document, const Limits &limits, std::size_t maxParagraphBytes)
    : BlockWriter(document, limits, maxParagraphBytes, nullptr) {
}

BlockWriter::BlockWriter(Document &document, const Limits &limits, std::size_t maxParagraphBytes,
                         std::size_t *sharedWorkRemaining)
    : BlockWriter(document, limits, maxParagraphBytes, sharedWorkRemaining, nullptr) {
}

BlockWriter::BlockWriter(Document &document, const Limits &limits, std::size_t maxParagraphBytes,
                         std::size_t *sharedWorkRemaining, std::size_t *sharedOutputRemaining)
    : document(document), limits(limits), boundedOutput(true), maxParagraphBytes(maxParagraphBytes),
      sharedWorkRemaining(sharedWorkRemaining), sharedOutputRemaining(sharedOutputRemaining) {
}

void BlockWriter::reserveOutput(std::size_t bytes) {
  if (!boundedOutput)
    return;

  if (bytes > limits.maxExpandedBytes - outputBytes)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Document output exceeds the expanded-content limit");

  if (sharedOutputRemaining && bytes > *sharedOutputRemaining) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Shared document output exceeds the expanded-content limit");
  }

  if (sharedOutputRemaining) {
    *sharedOutputRemaining -= bytes;
  }

  outputBytes += bytes;
}

void BlockWriter::reserveText(std::size_t bytes) {
  if (!boundedOutput)
    return;

  if (bytes > maxParagraphBytes - paragraphBytes)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Paragraph exceeds the configured text byte limit");

  reserveOutput(bytes);
  paragraphBytes += bytes;
}

void BlockWriter::text(std::string_view text, const Span &style) {
  consumeWork(sharedWorkRemaining, text.size());
  bool destinationReady{};

  for (const auto ch : text) {
    if (!current.preformatted && whitespace(ch)) {
      pendingSpace = !current.spans.empty();

      continue;
    }

    reserveText(pendingSpace ? 2 : 1);

    if (!destinationReady) {
      consumeWork(sharedWorkRemaining, style.link.size());
      if (!current.spans.empty()) {
        consumeWork(sharedWorkRemaining, current.spans.back().link.size());
      }

      if (current.spans.empty() || current.spans.back().bold != style.bold ||
          current.spans.back().italic != style.italic || current.spans.back().underline != style.underline ||
          current.spans.back().link != style.link || current.spans.back().code != style.code ||
          current.spans.back().authoredToken != style.authoredToken || current.spans.back().token != style.token) {
        consumeWork(sharedWorkRemaining, style.link.size());
        reserveOutput(style.link.size());
        current.spans.push_back(
          {{}, style.bold, style.italic, style.underline, style.link, style.code, style.authoredToken, style.token});
      }

      destinationReady = true;
    }

    auto &destination = current.spans.back().text;

    if (pendingSpace)
      destination += ' ';
    destination += ch;
    pendingSpace = false;
  }
}

void BlockWriter::flush() {
  if (!current.spans.empty() || current.preformatted) {
    if (document.blocks.size() >= limits.maxBlocks)
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Document blocks exceed the configured limit");
    if (current.codeGroup == 0 && !current.spans.empty() && std::ranges::all_of(current.spans, [](const auto &span) {
          return span.code;
        })) {
      current.codeGroup = nextCodeGroup();
      current.codeCandidate = true;
    }

    // Collapse only adjacent markup paragraph margins before publication. Retain
    // one maximum request so native rounding/clamping occurs once, not twice.
    const bool collapse = collapseMarkupMargins && previousMarkupParagraph && !document.blocks.empty() &&
                          std::holds_alternative<Paragraph>(document.blocks.back());

    if (collapse) {
      const auto &previous = std::get<Paragraph>(document.blocks.back());
      current.geometry.spaceBefore = std::max(current.geometry.spaceBefore, previous.geometry.spaceAfter);
      current.authoredGeometry.spaceBefore =
        current.authoredGeometry.spaceBefore || previous.authoredGeometry.spaceAfter;
    }

    document.blocks.emplace_back(std::move(current));

    if (trackLegacyBlocks)
      document.legacyBlockIndices.push_back(document.blocks.size() - 1);

    // Look up again after growth: emplace may invalidate the previous block.
    if (collapse)
      std::get<Paragraph>(document.blocks[document.blocks.size() - 2]).geometry.spaceAfter = 0;

    previousMarkupParagraph = collapseMarkupMargins;
  }

  current = {};
  collapseMarkupMargins = false;
  pendingSpace = false;
  paragraphBytes = 0;
}

void BlockWriter::image(std::string resource, std::string alternative) {
  flush();
  if (document.blocks.size() >= limits.maxBlocks)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Document blocks exceed the configured limit");
  if (boundedOutput && alternative.size() > maxParagraphBytes)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Image alternative exceeds the paragraph byte limit");

  reserveOutput(resource.size());
  reserveOutput(alternative.size());
  document.blocks.emplace_back(ImageBlock{std::move(resource), std::move(alternative)});

  if (trackLegacyBlocks)
    document.legacyBlockIndices.push_back(document.blocks.size() - 1);

  previousMarkupParagraph = false;
}

void BlockWriter::emptyLine() {
  flush();

  if (document.blocks.size() >= limits.maxBlocks)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Document blocks exceed the configured limit");

  Paragraph spacer;

  document.blocks.emplace_back(std::move(spacer));
  previousMarkupParagraph = false;
}

void BlockWriter::recordLegacyBlocks() {
  trackLegacyBlocks = true;
}

void BlockWriter::preserveWhitespace() {
  current.preformatted = true;
}

BlockWriter::Continuation BlockWriter::continuation() const {
  Continuation saved;
  saved.role = current.role;
  saved.authored = current.authoredGeometry;
  saved.geometry = current.geometry;
  saved.languageSize = current.language.size();
  std::ranges::copy(current.language, saved.language.begin());
  saved.heading = current.heading;
  saved.alignment = current.alignment;
  saved.collapseMargins = collapseMarkupMargins;
  return saved;
}

void BlockWriter::restore(const Continuation &saved) {
  paragraph(saved.heading, saved.alignment, false, saved.geometry, saved.collapseMargins);
  semantics(saved.role, saved.authored, std::string_view(saved.language.data(), saved.languageSize));
}

void BlockWriter::lineBreak() {
  const auto saved = continuation();
  flush();
  restore(saved);
}

void BlockWriter::inlineImage(std::string resource, std::string alternative) {
  const auto saved = continuation();
  image(std::move(resource), std::move(alternative));
  restore(saved);
}

void BlockWriter::paragraph(unsigned heading, std::optional<Alignment> alignment, bool preformatted,
                            ParagraphGeometry geometry, bool collapseMargins) {
  collapseMarkupMargins = collapseMargins;
  current.heading = heading;
  current.alignment = alignment;
  current.preformatted = preformatted;
  current.geometry = geometry;
}

void AuthoredParagraphGeometry::overlay(const AuthoredParagraphGeometry &source) {
  const auto apply = [&](double ParagraphGeometry::*value, bool ParagraphGeometryPresence::*present) {
    if (source.present.*present) {
      this->value.*value = source.value.*value;
      this->present.*present = true;
    }
  };
  apply(&ParagraphGeometry::leftInset, &ParagraphGeometryPresence::leftInset);
  apply(&ParagraphGeometry::rightInset, &ParagraphGeometryPresence::rightInset);
  apply(&ParagraphGeometry::firstLineIndent, &ParagraphGeometryPresence::firstLineIndent);
  apply(&ParagraphGeometry::spaceBefore, &ParagraphGeometryPresence::spaceBefore);
  apply(&ParagraphGeometry::spaceAfter, &ParagraphGeometryPresence::spaceAfter);
}

void BlockWriter::semantics(ParagraphRole role, ParagraphGeometryPresence authored, std::string_view language) {
  current.role = role;
  current.authoredGeometry = authored;

  language = declaredNaturalLanguage(language);
  if (current.language != language) {
    if (language.size() > limits.maxExpandedBytes - languageBytes) {
      throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Declared paragraph languages exceed the expanded-content limit");
    }
    languageBytes += language.size();
    reserveOutput(language.size());
    current.language = language;
  }
}

void BlockWriter::codeRegion(std::size_t group, bool candidate, std::string_view language) {
  if (group == 0) {
    return;
  }

  current.codeGroup = group;
  current.codeCandidate = candidate;

  if (!language.empty() && current.codeLanguage != language) {
    reserveOutput(language.size());
    current.codeLanguage = language;
  }
}

std::size_t BlockWriter::nextCodeGroup() {
  if (codeGroups >= limits.maxBlocks) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Code regions exceed the configured limit");
  }

  return ++codeGroups;
}

void BlockWriter::anchor(std::string target) {
  if (target.empty() || document.anchors.contains(target))
    return;
  if (document.anchors.size() >= limits.maxBlocks)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Anchors exceed the configured limit");
  reserveOutput(target.size());
  document.anchors.emplace(std::move(target), document.blocks.size());
}

void BlockWriter::contents(std::string title, std::string target, unsigned depth) {
  if (title.empty())
    return;
  if (document.contents.size() >= limits.maxBlocks)
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Contents entries exceed the configured limit");

  anchor(target);
  reserveOutput(title.size());
  reserveOutput(target.size());
  document.contents.push_back({std::move(title), std::move(target), depth});
}

std::string BlockWriter::generatedTarget() {
  // Authored local paths cannot contain a colon, and fragments start with '#'.
  // This document-private URI namespace therefore cannot shadow an authored ID.
  auto target = "reader:heading:" + std::to_string(document.contents.size());

  while (document.anchors.contains(target))
    target += '-';

  return target;
}

void appendXml(pugi::xml_node node, BlockWriter &writer, const ResolveImage &image, Span style, unsigned depth,
               unsigned inheritedHeading, unsigned sectionDepth, bool includeContents, bool preserveEmptyLines,
               ParagraphRole inheritedRole, std::string_view inheritedLanguage) {
  requireSize(depth, MAX_NESTING, "XML nesting");

  if (node.type() == pugi::node_pcdata || node.type() == pugi::node_cdata) {
    writer.text(node.value(), style);

    return;
  }

  const auto name = localName(node.name());

  if (name == "empty-line" && preserveEmptyLines) {
    writer.flush();

    const std::string id = node.attribute("id").value();

    if (!id.empty())
      writer.anchor("#" + id);

    writer.emptyLine();

    return;
  }

  const auto declaredLanguage = node.attribute("xml:lang");
  const auto language = declaredLanguage ? std::string_view(declaredLanguage.value()) : inheritedLanguage;
  const auto role = name == "poem" || name == "stanza" || name == "v"     ? ParagraphRole::VERSE
                    : name == "text-author" || name == "subtitle"         ? ParagraphRole::CAPTION
                    : inheritedRole == ParagraphRole::AUTO && name == "p" ? ParagraphRole::PROSE
                                                                          : inheritedRole;
  const auto heading = std::max(inheritedHeading, headingLevel(name));
  const bool codeParagraph = heading == 0 && (name == "p" || name == "v");
  const auto code = codeParagraph ? standaloneXmlCode(node) : pugi::xml_node{};

  if (name == "image")
    writer.flush();

  if (blockTag(name)) {
    writer.flush();
    writer.paragraph(heading, alignment(node.attribute("align").value()), static_cast<bool>(code));
    writer.semantics(role, {}, language);

    if (code) {
      const auto codeHint = codeLanguage(code, "code", false);

      writer.codeRegion(writer.nextCodeGroup(), codeHint.empty(), codeHint);
    }
  }

  if (name == "text-author") {
    writer.semantics(role, {}, language);
  }

  const std::string id = node.attribute("id").value();

  if (!id.empty())
    writer.anchor("#" + id);

  if (name == "section" && includeContents) {
    const auto titleNode = child(node, "title");
    std::string title;
    bool hasParagraphs{};

    // FB2 title paragraphs form one caption; inline spans remain contiguous.
    for (const auto paragraph : titleNode.children()) {
      if (localName(paragraph.name()) != "p")
        continue;

      hasParagraphs = true;

      const auto text = nodeText(paragraph);

      if (std::ranges::all_of(text, whitespace))
        continue;

      if (!title.empty())
        title += " — ";

      title += text;
    }

    if (!hasParagraphs)
      title = nodeText(titleNode);

    const auto target = id.empty() ? writer.generatedTarget() : "#" + id;

    writer.contents(title, target, sectionDepth);
  }

  if (name == "a") {
    for (auto attribute : node.attributes()) {
      if (localName(attribute.name()) == "href") {
        style.underline = style.underline || attribute.value()[0] != '\0';
        style.link = internalTarget({}, attribute.value());
      }
    }
  }

  if (name == "image") {
    std::string uri;

    for (auto attribute : node.attributes()) {
      if (localName(attribute.name()) == "href")
        uri = attribute.value();
    }

    writer.image(image(uri), node.attribute("alt").value());
  } else {
    const auto nextStyle = applyStyle(std::move(style), name);

    if (code) {
      // Container formatting whitespace is not part of the authored code unit.
      // Each CODE element keeps its own group; adjacent paragraphs never share lexer state implicitly.
      appendXml(code, writer, image, nextStyle, depth + 1, heading, sectionDepth, includeContents, preserveEmptyLines,
                role, language);
    } else {
      for (auto child : node.children()) {
        appendXml(child, writer, image, nextStyle, depth + 1, heading, sectionDepth + (name == "section" ? 1 : 0),
                  includeContents, preserveEmptyLines, role, language);
      }
    }
  }

  if (blockTag(name))
    writer.flush();
}

void appendHtml(std::span<const std::uint8_t> html, BlockWriter &writer, const ResolveImage &image,
                std::string_view base, const MarkupOptions &options) {
  using HtmlDocument = std::unique_ptr<lxb_html_document_t, decltype(&lxb_html_document_destroy)>;
  HtmlDocument document(lxb_html_document_create(), lxb_html_document_destroy);

  if (!document)
    throw std::bad_alloc{};

  const auto status = lxb_html_document_parse(document.get(), html.data(), html.size());

  if (status != LXB_STATUS_OK) {
    if (status == LXB_STATUS_ERROR_MEMORY_ALLOCATION)
      throw std::bad_alloc{};
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "HTML parser could not read the book content");
  }

  auto *body = lxb_html_document_body_element(document.get());

  if (!body)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "HTML content has no body");

  const MarkupNode bodyNode(lxb_dom_interface_node(body));
  const MarkupNode root(lxb_dom_interface_node(lxb_dom_document_element(&document->dom_document)));

  auto prepared = prepareMarkup(root, bodyNode, writer, options);

  writer.anchor(canonicalPath(base));
  appendHtmlNode(
    bodyNode, writer, image, {}, 0, base, prepared,
    {.naturalLanguage = root.hasAttribute("xml:lang") ? root.attribute("xml:lang") : root.attribute("lang")});
  writer.flush();
}

void appendXhtml(std::span<const std::uint8_t> bytes, BlockWriter &writer, const ResolveImage &image,
                 std::string_view base, const Limits &limits, const std::function<void(std::size_t)> &chargeDecoded,
                 const MarkupOptions &options) {
  pugi::xml_document document;
  XmlNamespaces namespaces;

  const auto decodedBytes = parseXhtml(document, bytes, limits, namespaces);

  chargeDecoded(decodedBytes);

  const auto element = document.document_element();

  const MarkupNode root(element, &namespaces, namespaces.resolve(element, element.name()).empty());
  MarkupNode body;

  for (auto item = root.firstChild(); item; item = item.nextSibling()) {
    if (item.name() == "body") {
      body = item;

      break;
    }
  }

  auto prepared = prepareMarkup(root, body, writer, options);

  writer.anchor(canonicalPath(base));
  appendHtmlNode(
    body, writer, image, {}, 0, base, prepared,
    {.naturalLanguage = root.hasAttribute("xml:lang") ? root.attribute("xml:lang") : root.attribute("lang")});
  writer.flush();
}

} // namespace reader::formats
