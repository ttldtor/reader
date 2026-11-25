#pragma once

#include "reader/document.hpp"
#include <lexbor/dom/interfaces/text.h>
#include <lexbor/html/html.h>
#include <map>
#include <pugixml.hpp>
#include <string>
#include <string_view>
#include <unordered_map>

namespace reader::formats {
inline constexpr std::string_view XHTML_NAMESPACE = "http://www.w3.org/1999/xhtml";
inline constexpr std::string_view XML_NAMESPACE = "http://www.w3.org/XML/1998/namespace";
inline constexpr std::string_view XMLNS_NAMESPACE = "http://www.w3.org/2000/xmlns/";
inline constexpr std::string_view SVG_NAMESPACE = "http://www.w3.org/2000/svg";
inline constexpr std::string_view XLINK_NAMESPACE = "http://www.w3.org/1999/xlink";

inline std::string_view qualifiedLocalName(std::string_view name) {
  const auto colon = name.find(':');

  return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

// Owns only binding containers; prefixes/URIs borrow the prepared XML DOM.
// Cache declaration-bearing nodes once to avoid repeated linear attribute scans.
class XmlNamespaces {
public:
  void observe(pugi::xml_node node) {
    std::map<std::string_view, std::string_view> *bindings{};

    for (auto attribute : node.attributes()) {
      const std::string_view key(attribute.name());

      if (key != "xmlns" && !key.starts_with("xmlns:")) {
        continue;
      }

      if (!bindings) {
        bindings = &declarations[node.internal_object()];
      }

      const auto prefix = key == "xmlns" ? std::string_view{} : key.substr(6);

      if (!bindings->emplace(prefix, attribute.value()).second) {
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Duplicate XHTML namespace declaration");
      }
    }
  }

  std::string_view resolve(pugi::xml_node node, std::string_view name, bool attribute = false) const {
    const auto colon = name.find(':');
    const auto prefix = colon == std::string_view::npos ? std::string_view{} : name.substr(0, colon);

    if (colon != std::string_view::npos &&
        (prefix.empty() || colon + 1 == name.size() || name.find(':', colon + 1) != std::string_view::npos)) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Invalid XHTML qualified name");
    }

    if (prefix == "xml") {
      return XML_NAMESPACE;
    }

    if (prefix == "xmlns" || (attribute && name == "xmlns")) {
      return XMLNS_NAMESPACE;
    }

    if (prefix.empty() && attribute) {
      return {};
    }

    for (auto current = node; current; current = current.parent()) {
      const auto scope = declarations.find(current.internal_object());

      if (scope == declarations.end()) {
        continue;
      }

      const auto binding = scope->second.find(prefix);

      if (binding == scope->second.end()) {
        continue;
      }

      if (!prefix.empty() && binding->second.empty()) {
        throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Unbound XHTML namespace prefix");
      }

      return binding->second;
    }

    if (!prefix.empty()) {
      throw ReaderError(ErrorCode::INVALID_DOCUMENT, "Undeclared XHTML namespace prefix");
    }

    return {};
  }

private:
  std::unordered_map<pugi::xml_node_struct *, std::map<std::string_view, std::string_view>> declarations;
};

// Synchronous, non-owning view. The caller retains its complete parsed DOM.
class MarkupNode {
public:
  MarkupNode() = default;

  explicit MarkupNode(lxb_dom_node_t *node) : html(node) {}

  MarkupNode(pugi::xml_node node, const XmlNamespaces *resolver, bool legacy = false)
      : xml(node), namespaces(resolver), legacyXml(legacy) {}

  explicit operator bool() const { return html || xml; }

  bool operator==(const MarkupNode &other) const { return html == other.html && xml == other.xml; }

  bool isHtml() const noexcept { return html != nullptr; }

  // Identity borrows this node's DOM and is valid only while that DOM is retained.
  const void *identity() const noexcept {
    return html ? static_cast<const void *>(html) : static_cast<const void *>(xml.internal_object());
  }

  bool isText() const {
    return html ? html->type == LXB_DOM_NODE_TYPE_TEXT
                : xml.type() == pugi::node_pcdata || xml.type() == pugi::node_cdata;
  }

  bool isElement() const {
    return html ? html->type == LXB_DOM_NODE_TYPE_ELEMENT : xml.type() == pugi::node_element;
  }

  bool isSemanticElement() const {
    if (!isElement()) {
      return false;
    }

    if (html) {
      return true;
    }

    const auto uri = namespaces->resolve(xml, xml.name());

    return uri == XHTML_NAMESPACE || (legacyXml && uri.empty());
  }

  MarkupNode firstChild() const {
    return html ? MarkupNode(html->first_child) : MarkupNode(xml.first_child(), namespaces, legacyXml);
  }

  MarkupNode nextSibling() const {
    return html ? MarkupNode(html->next) : MarkupNode(xml.next_sibling(), namespaces, legacyXml);
  }

  MarkupNode parent() const {
    return html ? MarkupNode(html->parent) : MarkupNode(xml.parent(), namespaces, legacyXml);
  }

  std::string_view text() const {
    if (!isText()) {
      return {};
    }

    if (html) {
      const auto &value = lxb_dom_interface_text(html)->char_data.data;

      return {reinterpret_cast<const char *>(value.data), value.length};
    }

    return xml.value();
  }

  std::string_view name() const {
    if (!isElement()) {
      return {};
    }

    if (html) {
      std::size_t length{};
      const auto *value = lxb_dom_element_local_name(lxb_dom_interface_element(html), &length);

      return {reinterpret_cast<const char *>(value), length};
    }

    const auto uri = namespaces->resolve(xml, xml.name());
    const auto local = qualifiedLocalName(xml.name());

    if (uri == SVG_NAMESPACE && local == "image") {
      return local;
    }

    return uri == XHTML_NAMESPACE || (legacyXml && uri.empty()) ? local : std::string_view{};
  }

  std::string_view attribute(std::string_view name) const {
    if (!isElement()) {
      return {};
    }

    if (html) {
      std::size_t length{};
      const auto *value = lxb_dom_element_get_attribute(lxb_dom_interface_element(html),
                                                        reinterpret_cast<const lxb_char_t *>(name.data()),
                                                        name.size(), &length);

      return value ? std::string_view(reinterpret_cast<const char *>(value), length) : std::string_view{};
    }

    for (auto item : xml.attributes()) {
      const std::string_view key(item.name());

      if (name == "xlink:href") {
        if (qualifiedLocalName(key) == "href" && namespaces->resolve(xml, key, true) == XLINK_NAMESPACE) {
          return item.value();
        }
      } else if (key == name) {
        return item.value();
      }
    }

    return {};
  }

  bool hasAttribute(std::string_view name) const {
    if (!isElement()) {
      return false;
    }

    if (html) {
      return lxb_dom_element_has_attribute(lxb_dom_interface_element(html),
                                           reinterpret_cast<const lxb_char_t *>(name.data()), name.size());
    }

    for (auto item : xml.attributes()) {
      if (std::string_view(item.name()) == name) {
        return true;
      }
    }

    return false;
  }

  std::string textContent() const {
    std::string result;
    auto current = firstChild();

    while (current) {
      if (current.isText()) {
        result += current.text();
      }

      if (current.firstChild()) {
        current = current.firstChild();
        continue;
      }

      while (current != *this && !current.nextSibling()) {
        current = current.parent();
      }

      if (current == *this) {
        break;
      }

      current = current.nextSibling();
    }

    return result;
  }

private:
  lxb_dom_node_t *html{};
  pugi::xml_node xml;
  const XmlNamespaces *namespaces{};
  bool legacyXml{};
};
} // namespace reader::formats
