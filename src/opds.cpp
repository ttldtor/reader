// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/opds.hpp"
#include "reader/document.hpp"
#include "reader/http.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <lexbor/dom/interfaces/text.h>
#include <lexbor/html/html.h>
#include <memory>
#include <pugixml.hpp>
#include <string>

namespace reader {
namespace {
constexpr std::string_view ATOM = "http://www.w3.org/2005/Atom";
constexpr std::string_view DC = "http://purl.org/dc/terms/";
constexpr std::string_view DC_ELEMENTS = "http://purl.org/dc/elements/1.1/";
constexpr std::string_view OPENSEARCH = "http://a9.com/-/spec/opensearch/1.1/";
constexpr std::string_view ACQUISITION = "http://opds-spec.org/acquisition";

[[noreturn]] void invalid(std::string message) {
  throw ReaderError(ErrorCode::INVALID_DOCUMENT, std::move(message));
}

[[noreturn]] void limited(std::string message) {
  throw ReaderError(ErrorCode::LIMIT_EXCEEDED, std::move(message));
}

void validateUtf8(std::string_view s) {
  for (std::size_t i = 0; i < s.size();) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    std::size_t n = c < 0x80                 ? 1
                    : c >= 0xc2 && c <= 0xdf ? 2
                    : c >= 0xe0 && c <= 0xef ? 3
                    : c >= 0xf0 && c <= 0xf4 ? 4
                                             : 0;
    if (!n || n > s.size() - i)
      invalid("Invalid UTF-8 in OPDS XML");
    std::uint32_t scalar = n == 1 ? c : c & (0x7fU >> n);
    for (std::size_t j = 1; j < n; ++j) {
      auto next = static_cast<unsigned char>(s[i + j]);
      if ((next & 0xc0) != 0x80)
        invalid("Invalid UTF-8 in OPDS XML");
      scalar = (scalar << 6) | (next & 0x3f);
    }
    if ((n == 2 && scalar < 0x80) || (n == 3 && scalar < 0x800) || (n == 4 && scalar < 0x10000) || scalar > 0x10ffff ||
        (scalar >= 0xd800 && scalar <= 0xdfff) || (scalar < 0x20 && scalar != 9 && scalar != 10 && scalar != 13) ||
        scalar == 0xfffe || scalar == 0xffff)
      invalid("Invalid Unicode scalar in OPDS XML");
    i += n;
  }
}

void validateCharacterReferences(std::string_view xml) {
  for (std::size_t i = 0; i < xml.size();) {
    if (xml.substr(i).starts_with("<!--") || xml.substr(i).starts_with("<![CDATA[") ||
        xml.substr(i).starts_with("<?")) {
      const auto ending = xml.substr(i).starts_with("<!--")        ? "-->"
                          : xml.substr(i).starts_with("<![CDATA[") ? "]]>"
                                                                   : "?>";
      const auto end = xml.find(ending, i + 2);
      if (end == xml.npos)
        return; // XML parsing reports the unterminated construct.
      i = end + std::string_view(ending).size();
      continue;
    }
    if (xml[i] != '&') {
      ++i;
      continue;
    }
    if (!xml.substr(i).starts_with("&#")) {
      const auto end = xml.find(';', i + 1);
      if (end == xml.npos)
        invalid("Invalid XML entity reference");
      const auto name = xml.substr(i + 1, end - i - 1);
      if (name != "amp" && name != "lt" && name != "gt" && name != "quot" && name != "apos")
        invalid("Unsupported XML entity reference");
      i = end + 1;
      continue;
    }
    auto pos = i + 2;
    const bool hex = pos < xml.size() && xml[pos] == 'x';
    if (hex)
      ++pos;
    const auto first = pos;
    std::uint32_t scalar{};
    const std::uint32_t radix = hex ? 16 : 10;
    bool overflow = false;
    for (; pos < xml.size(); ++pos) {
      const unsigned char c = static_cast<unsigned char>(xml[pos]);
      const unsigned digit = c >= '0' && c <= '9'          ? c - '0'
                             : hex && c >= 'a' && c <= 'f' ? c - 'a' + 10
                             : hex && c >= 'A' && c <= 'F' ? c - 'A' + 10
                                                           : 255;
      if (digit >= radix)
        break;
      if (scalar > (0x10ffffU - digit) / radix)
        overflow = true;
      else
        scalar = scalar * radix + digit;
    }
    if (pos == first || pos == xml.size() || xml[pos] != ';')
      invalid("Invalid XML character reference");
    if (overflow || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff) ||
        (scalar < 0x20 && scalar != 9 && scalar != 10 && scalar != 13) || scalar == 0xfffe || scalar == 0xffff)
      invalid("Invalid XML character reference");
    i = pos + 1;
  }
}

std::string_view localName(std::string_view name) {
  auto colon = name.find(':');
  return colon == name.npos ? name : name.substr(colon + 1);
}

std::string namespaceUri(pugi::xml_node node) {
  std::string_view name(node.name());
  const auto colon = name.find(':');
  std::string attr = colon == name.npos ? "xmlns" : "xmlns:" + std::string(name.substr(0, colon));
  for (auto current = node; current; current = current.parent()) {
    if (auto ns = current.attribute(attr.c_str()))
      return ns.value();
  }
  return {};
}

bool element(pugi::xml_node node, std::string_view ns, std::string_view name) {
  return node.type() == pugi::node_element && localName(node.name()) == name && namespaceUri(node) == ns;
}

struct Budget {
  const OpdsLimits &limits;
  std::size_t retained{};

  std::string take(std::string_view value, std::size_t maximum) {
    // Numeric character references are decoded by pugixml after input validation.
    validateUtf8(value);
    if (value.size() > maximum || retained > limits.maxRetainedBytes ||
        value.size() > limits.maxRetainedBytes - retained)
      limited("OPDS retained text exceeds configured limit");
    retained += value.size();
    return std::string(value);
  }

  std::string take(std::string_view value) {
    return take(value, limits.maxFieldBytes);
  }
};

void validateTree(pugi::xml_node node, const OpdsLimits &limits, std::size_t depth, std::size_t &count) {
  if (depth > limits.maxDepth || ++count > limits.maxNodes)
    limited("OPDS XML tree exceeds configured limit");
  for (auto child : node.children())
    validateTree(child, limits, depth + 1, count);
}

pugi::xml_document parseXml(std::string_view xml, const OpdsLimits &limits) {
  // Public limits may be tightened, but cannot disable the parser's hard ceiling.
  const OpdsLimits ceiling;
  if (limits.maxInputBytes > ceiling.maxInputBytes || limits.maxDepth > ceiling.maxDepth ||
      limits.maxNodes > ceiling.maxNodes || limits.maxEntries > ceiling.maxEntries ||
      limits.maxLinks > ceiling.maxLinks || limits.maxAuthors > ceiling.maxAuthors ||
      limits.maxFieldBytes > ceiling.maxFieldBytes || limits.maxRetainedBytes > ceiling.maxRetainedBytes ||
      limits.maxDescriptionBytes > ceiling.maxDescriptionBytes)
    limited("OPDS limits exceed parser hard ceiling");
  if (xml.size() > limits.maxInputBytes)
    limited("OPDS XML exceeds configured byte limit");
  validateUtf8(xml);
  validateCharacterReferences(xml);
  if (xml.find("<!DOCTYPE") != xml.npos || xml.find("<!ENTITY") != xml.npos)
    invalid("OPDS XML DTDs are not supported");
  pugi::xml_document doc;
  auto result = doc.load_buffer(xml.data(), xml.size(), pugi::parse_default | pugi::parse_doctype, pugi::encoding_utf8);
  if (result.status == pugi::status_no_document_element) {
    invalid("No OPDS catalogue document: the response is empty or contains only an XML declaration.");
  }

  if (!result || !doc.document_element()) {
    invalid("Malformed or incomplete OPDS XML received from the server.");
  }

  std::size_t count{};
  validateTree(doc.document_element(), limits, 1, count);
  return doc;
}

std::string nodeText(pugi::xml_node node, std::size_t limit) {
  std::string result;
  std::function<void(pugi::xml_node)> append = [&](pugi::xml_node current) {
    for (auto child : current.children()) {
      if (child.type() == pugi::node_pcdata || child.type() == pugi::node_cdata) {
        std::string_view part(child.value());
        if (part.size() > limit - result.size())
          limited("OPDS text field exceeds configured limit");
        result.append(part);
      } else if (child.type() == pugi::node_element)
        append(child);
    }
  };
  append(node);
  return result;
}

std::string trim(std::string value) {
  const auto space = [](unsigned char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
  };
  auto first = std::find_if_not(value.begin(), value.end(), space);
  auto last = std::find_if_not(value.rbegin(), value.rend(), space).base();
  return first >= last ? std::string{} : std::string(first, last);
}

std::string mediaTypeBase(std::string_view value) {
  auto semi = value.find(';');
  auto type = trim(std::string(value.substr(0, semi)));
  std::transform(type.begin(), type.end(), type.begin(), [](unsigned char c) {
    return static_cast<char>(std::tolower(c));
  });
  return type;
}

bool descriptionBlock(std::string_view name) {
  return name == "p" || name == "div" || name == "br" || name == "li" || name == "blockquote" || name == "h1" ||
         name == "h2" || name == "h3" || name == "h4" || name == "h5" || name == "h6";
}

class DescriptionText {
public:
  explicit DescriptionText(std::size_t limit) : limit_(limit) {
  }

  void add(std::string_view value) {
    for (const unsigned char c : value) {
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
        if (!text_.empty() && !break_)
          space_ = true;
        continue;
      }

      if (break_ && !text_.empty())
        append('\n');
      else if (space_ && !text_.empty())
        append(' ');
      break_ = false;
      space_ = false;
      append(static_cast<char>(c));
    }
  }

  void block() {
    space_ = false;
    break_ = !text_.empty();
  }

  void addPlain(std::string_view value) {
    std::size_t start{};
    for (std::size_t i = 0; i < value.size(); ++i) {
      if (value[i] != '\n' && value[i] != '\r')
        continue;
      add(value.substr(start, i - start));
      block();
      if (value[i] == '\r' && i + 1 < value.size() && value[i + 1] == '\n')
        ++i;
      start = i + 1;
    }
    add(value.substr(start));
  }

  std::string finish() {
    validateUtf8(text_);
    return std::move(text_);
  }

private:
  void append(char c) {
    if (text_.size() >= limit_)
      limited("OPDS description exceeds configured byte limit");
    text_ += c;
  }

  std::size_t limit_;
  std::string text_;
  bool space_{}, break_{};
};

void xmlDescription(pugi::xml_node node, DescriptionText &text, bool preserveLines = false) {
  for (auto child : node.children()) {
    if (child.type() == pugi::node_pcdata || child.type() == pugi::node_cdata) {
      if (preserveLines)
        text.addPlain(child.value());
      else
        text.add(child.value());
    } else if (child.type() == pugi::node_element) {
      auto name = mediaTypeBase(localName(child.name()));
      if (name == "script" || name == "style")
        continue;
      if (descriptionBlock(name))
        text.block();
      xmlDescription(child, text, preserveLines);
      if (descriptionBlock(name))
        text.block();
    }
  }
}

void htmlDescription(lxb_dom_node_t *node, DescriptionText &text, const OpdsLimits &limits, std::size_t depth,
                     std::size_t &nodes) {
  if (depth > limits.maxDepth || ++nodes > limits.maxNodes)
    limited("OPDS HTML description tree exceeds configured limit");
  for (auto *child = node->first_child; child; child = child->next) {
    if (child->type == LXB_DOM_NODE_TYPE_TEXT) {
      if (++nodes > limits.maxNodes)
        limited("OPDS HTML description tree exceeds configured limit");
      const auto &data = lxb_dom_interface_text(child)->char_data.data;
      text.add({reinterpret_cast<const char *>(data.data), data.length});
    } else if (child->type == LXB_DOM_NODE_TYPE_ELEMENT) {
      std::size_t length{};
      const auto *raw = lxb_dom_element_local_name(lxb_dom_interface_element(child), &length);
      const std::string_view name(reinterpret_cast<const char *>(raw), length);
      if (name == "script" || name == "style")
        continue;
      if (descriptionBlock(name))
        text.block();
      htmlDescription(child, text, limits, depth + 1, nodes);
      if (descriptionBlock(name))
        text.block();
    }
  }
}

std::string description(pugi::xml_node node, const OpdsLimits &limits) {
  if (node.attribute("src"))
    return {};
  const auto type = mediaTypeBase(node.attribute("type").value());
  DescriptionText result(limits.maxDescriptionBytes);
  if (type.empty() || type == "text" || type == "text/plain") {
    xmlDescription(node, result, true);
  } else if (type == "xhtml" || type == "application/xhtml+xml") {
    xmlDescription(node, result);
  } else if (type == "html" || type == "text/html") {
    const auto html = nodeText(node, limits.maxDescriptionBytes);
    using Document = std::unique_ptr<lxb_html_document_t, decltype(&lxb_html_document_destroy)>;
    Document document(lxb_html_document_create(), lxb_html_document_destroy);
    if (!document)
      throw std::bad_alloc{};
    const auto status =
      lxb_html_document_parse(document.get(), reinterpret_cast<const lxb_char_t *>(html.data()), html.size());
    if (status == LXB_STATUS_ERROR_MEMORY_ALLOCATION)
      throw std::bad_alloc{};
    if (status != LXB_STATUS_OK)
      invalid("Could not parse OPDS HTML description");
    auto *body = lxb_html_document_body_element(document.get());
    if (!body)
      invalid("OPDS HTML description has no body");
    std::size_t nodes{};
    htmlDescription(lxb_dom_interface_node(body), result, limits, 1, nodes);
  }
  return result.finish();
}

// Keep each URI-template expression opaque to URL resolution: an optional
// placeholder's '?' is template syntax, not the start of a URL query.
std::string resolveTemplate(std::string_view base, std::string_view value) {
  constexpr std::string_view MARKER = "__reader_opds_template_";
  if (value.find(MARKER) != value.npos || base.find(MARKER) != base.npos)
    invalid("Invalid OPDS search template");
  std::string protectedValue;
  std::vector<std::string> placeholders;
  for (std::size_t i = 0; i < value.size();) {
    if (value[i] == '}')
      invalid("Malformed OpenSearch placeholder");
    if (value[i] != '{') {
      protectedValue += value[i++];
      continue;
    }
    auto end = value.find('}', i + 1);
    if (end == value.npos || value.substr(i + 1, end - i - 1).find('{') != value.npos)
      invalid("Malformed OpenSearch placeholder");
    auto marker = std::string(MARKER) + std::to_string(placeholders.size()) + "__";
    placeholders.emplace_back(value.substr(i, end - i + 1));
    protectedValue += marker;
    i = end + 1;
  }
  auto resolved = resolveHttpUrl(base, protectedValue);
  for (std::size_t i = 0; i < placeholders.size(); ++i) {
    auto marker = std::string(MARKER) + std::to_string(i) + "__";
    auto pos = resolved.find(marker);
    if (pos == std::string::npos)
      invalid("Cannot resolve OpenSearch placeholder");
    resolved.replace(pos, marker.size(), placeholders[i]);
  }
  return resolved;
}

std::string baseFor(pugi::xml_node node, std::string base) {
  std::vector<pugi::xml_node> chain;
  for (auto current = node; current && current.type() == pugi::node_element; current = current.parent())
    chain.push_back(current);
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    if (auto baseAttr = it->attribute("xml:base"))
      base = resolveHttpUrl(base, baseAttr.value());
  }
  return base;
}

OpdsLink readLink(pugi::xml_node node, std::string_view documentUrl, Budget &budget) {
  auto href = node.attribute("href");
  if (!href || !*href.value())
    invalid("OPDS link has no href");
  if (std::string_view(href.value()).size() > budget.limits.maxFieldBytes)
    limited("OPDS link exceeds configured byte limit");
  auto base = baseFor(node, std::string(documentUrl));
  OpdsLink link;
  link.rel = budget.take(node.attribute("rel").value());
  link.type = budget.take(node.attribute("type").value());
  link.title = budget.take(node.attribute("title").value());
  link.url = budget.take(resolveTemplate(base, href.value()));
  for (auto child : node.children()) {
    if (element(child, "http://opds-spec.org/2010/catalog", "indirectAcquisition"))
      link.indirect = true;
  }
  return link;
}

void readLinks(pugi::xml_node parent, std::string_view base, Budget &budget, std::vector<OpdsLink> &links) {
  for (auto child : parent.children()) {
    if (!element(child, ATOM, "link"))
      continue;
    if (links.size() >= budget.limits.maxLinks)
      limited("Too many OPDS links");
    links.push_back(readLink(child, base, budget));
  }
}

OpdsEntry readEntry(pugi::xml_node node, std::string_view base, Budget &budget) {
  OpdsEntry entry;
  for (auto child : node.children()) {
    if (element(child, ATOM, "id"))
      entry.id = budget.take(trim(nodeText(child, budget.limits.maxFieldBytes)));
    else if (element(child, ATOM, "title"))
      entry.metadata.title = budget.take(trim(nodeText(child, budget.limits.maxFieldBytes)));
    else if (element(child, ATOM, "author")) {
      for (auto author : child.children()) {
        if (!element(author, ATOM, "name"))
          continue;
        if (entry.metadata.authors.size() >= budget.limits.maxAuthors)
          limited("Too many OPDS authors");
        entry.metadata.authors.push_back(budget.take(trim(nodeText(author, budget.limits.maxFieldBytes))));
      }
    } else if (element(child, DC, "creator") || element(child, DC_ELEMENTS, "creator")) {
      if (entry.metadata.authors.size() >= budget.limits.maxAuthors)
        limited("Too many OPDS authors");
      entry.metadata.authors.push_back(budget.take(trim(nodeText(child, budget.limits.maxFieldBytes))));
    } else if (element(child, DC, "language") || element(child, DC_ELEMENTS, "language")) {
      entry.metadata.language = budget.take(trim(nodeText(child, budget.limits.maxFieldBytes)));
    } else if (element(child, DC, "identifier") || element(child, DC_ELEMENTS, "identifier")) {
      if (entry.metadata.identifiers.size() >= budget.limits.maxAuthors)
        limited("Too many OPDS identifiers");
      entry.metadata.identifiers.push_back({{}, budget.take(trim(nodeText(child, budget.limits.maxFieldBytes)))});
    }
  }
  if (entry.id.empty())
    invalid("OPDS entry has no identity");

  // Select in two passes: content is never parsed if a usable summary exists,
  // even when the feed lists content first.
  std::string selected;
  for (const auto name : {"summary", "content"}) {
    for (auto child : node.children()) {
      if (element(child, ATOM, name)) {
        selected = description(child, budget.limits);
        if (!selected.empty())
          break;
      }
    }
    if (!selected.empty())
      break;
  }
  entry.description = budget.take(selected, budget.limits.maxDescriptionBytes);
  entry.metadata.embedded = !entry.metadata.title.empty() || !entry.metadata.authors.empty();
  readLinks(node, base, budget, entry.links);
  return entry;
}

bool hasRelation(std::string_view rel, std::string_view token) {
  for (std::size_t i = 0; i < rel.size();) {
    while (i < rel.size() && std::isspace(static_cast<unsigned char>(rel[i])))
      ++i;
    auto j = i;
    while (j < rel.size() && !std::isspace(static_cast<unsigned char>(rel[j])))
      ++j;
    if (rel.substr(i, j - i) == token)
      return true;
    i = j;
  }
  return false;
}
} // namespace

OpdsFeed parseOpdsFeed(std::string_view xml, std::string_view effectiveUrl, const OpdsLimits &limits) {
  auto doc = parseXml(xml, limits);
  auto root = doc.document_element();
  Budget budget{limits};
  OpdsFeed feed;
  feed.url = budget.take(normalizeHttpUrl(effectiveUrl));
  if (element(root, ATOM, "entry")) {
    if (!limits.maxEntries)
      limited("Too many OPDS entries");
    feed.entries.push_back(readEntry(root, feed.url, budget));
    return feed;
  }
  if (std::string_view(root.name()) == "html") {
    invalid("The server returned an HTML page instead of an OPDS catalogue.");
  }

  if (!element(root, ATOM, "feed")) {
    invalid("The response is XML, but is not an OPDS Atom feed or entry.");
  }

  for (auto child : root.children()) {
    if (element(child, ATOM, "title"))
      feed.title = budget.take(trim(nodeText(child, limits.maxFieldBytes)));
    else if (element(child, ATOM, "entry")) {
      if (feed.entries.size() >= limits.maxEntries)
        limited("Too many OPDS entries");
      feed.entries.push_back(readEntry(child, feed.url, budget));
    }
  }
  readLinks(root, feed.url, budget, feed.links);
  return feed;
}

std::string parseOpdsSearch(std::string_view xml, std::string_view effectiveUrl, const OpdsLimits &limits) {
  auto doc = parseXml(xml, limits);
  auto root = doc.document_element();
  if (!element(root, OPENSEARCH, "OpenSearchDescription"))
    invalid("Expected OpenSearch description");
  auto base = normalizeHttpUrl(effectiveUrl);
  Budget budget{limits};
  for (auto child : root.children()) {
    if (!element(child, OPENSEARCH, "Url"))
      continue;
    const auto type = mediaTypeBase(child.attribute("type").value());
    if (type != "application/atom+xml" && type != "application/opds+xml")
      continue;
    auto templ = child.attribute("template");
    if (!templ || !*templ.value())
      continue;
    if (std::string_view(templ.value()).size() > limits.maxFieldBytes)
      limited("OpenSearch template exceeds configured byte limit");
    auto result = budget.take(resolveTemplate(baseFor(child, base), templ.value()));
    // Validate placeholders and URL without issuing a request.
    (void)expandOpdsSearch(result, "test");
    return result;
  }
  invalid("OpenSearch description has no supported Atom result template");
}

std::string expandOpdsSearch(std::string_view uriTemplate, std::string_view terms) {
  validateUtf8(terms);
  if (terms.size() > 4096 || uriTemplate.size() > 4096)
    limited("OPDS search exceeds configured limit");
  std::string result;
  bool found = false;
  for (std::size_t i = 0; i < uriTemplate.size();) {
    if (uriTemplate[i] == '}')
      invalid("Malformed OpenSearch placeholder");
    if (uriTemplate[i] != '{') {
      result += uriTemplate[i++];
      continue;
    }
    auto end = uriTemplate.find('}', i + 1);
    if (end == uriTemplate.npos)
      invalid("Malformed OpenSearch placeholder");
    auto key = uriTemplate.substr(i + 1, end - i - 1);
    const bool optional = !key.empty() && key.back() == '?';
    if (optional)
      key.remove_suffix(1);
    if (key == "searchTerms") {
      result += encodeHttpQuery(terms);
      found = true;
    } else if (key == "count")
      result += "100";
    else if (key == "startIndex" || key == "startPage")
      result += "1";
    else if (key == "language")
      result += "*";
    else if (key == "inputEncoding" || key == "outputEncoding")
      result += "UTF-8";
    else if (!optional)
      invalid("Unsupported required OpenSearch placeholder");
    i = end + 1;
  }
  if (!found)
    invalid("OpenSearch template has no searchTerms");
  return normalizeHttpUrl(result);
}

std::string opdsFormatExtension(std::string_view mediaType) {
  const auto type = mediaTypeBase(mediaType);
  if (type == "application/epub+zip")
    return ".epub";
  if (type == "application/fb2+zip" || type == "application/x-fictionbook+zip")
    return ".fb2.zip";
  if (type == "application/x-fictionbook+xml" || type == "application/fb2+xml")
    return ".fb2";
  if (type == "application/x-mobipocket-ebook" || type == "application/vnd.amazon.ebook")
    return ".mobi";
  if (type == "application/pdf")
    return ".pdf";
  if (type == "image/vnd.djvu" || type == "image/x.djvu")
    return ".djvu";
  if (type == "text/plain")
    return ".txt";
  if (type == "application/rtf" || type == "text/rtf")
    return ".rtf";
  if (type == "application/vnd.openxmlformats-officedocument.wordprocessingml.document")
    return ".docx";
  if (type == "application/vnd.oasis.opendocument.text")
    return ".odt";
  return {};
}

bool isOpdsAcquisition(const OpdsLink &link) {
  const bool restricted = hasRelation(link.rel, "http://opds-spec.org/acquisition/buy") ||
                          hasRelation(link.rel, "http://opds-spec.org/acquisition/borrow") ||
                          hasRelation(link.rel, "http://opds-spec.org/acquisition/subscribe") ||
                          hasRelation(link.rel, "http://opds-spec.org/acquisition/sample");
  return !restricted && !link.indirect && !opdsFormatExtension(link.type).empty() &&
         (hasRelation(link.rel, ACQUISITION) || hasRelation(link.rel, "http://opds-spec.org/acquisition/open-access"));
}
} // namespace reader
