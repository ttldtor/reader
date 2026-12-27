// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "markup_styles.hpp"
#include "../syntax/registry.hpp"
#include "internal.hpp"
#include "markup_node.hpp"
#include <optional>

namespace reader::formats {
namespace {
// Include html/body wrappers outside the shared body extraction depth.
constexpr unsigned MAX_STYLE_DOM_DEPTH = 256 + 2;
constexpr std::size_t MAX_BOOK_CONTEXT_BYTES = 512;

template <class Visitor> bool visitMarkup(MarkupNode node, Visitor &visitor, unsigned depth = 0) {
  requireSize(depth, MAX_STYLE_DOM_DEPTH, "Stylesheet DOM nesting");

  if (!visitor(node)) {
    return false;
  }

  for (auto child = node.firstChild(); child; child = child.nextSibling()) {
    if (!visitMarkup(child, visitor, depth + 1)) {
      return false;
    }
  }

  return true;
}

std::optional<std::string> inlineStylesheet(MarkupNode node, std::size_t maxBytes) {
  std::string source;

  for (auto child = node.firstChild(); child; child = child.nextSibling()) {
    if (!child.isText()) {
      continue;
    }

    const auto text = child.text();

    if (text.size() > maxBytes - source.size()) {
      return std::nullopt;
    }

    source += text;
  }

  return source;
}

bool cssWord(std::string_view actual, std::string_view expected) {
  if (actual.size() != expected.size()) {
    return false;
  }

  for (std::size_t index = 0; index < actual.size(); ++index) {
    auto ch = actual[index];

    if (ch >= 'A' && ch <= 'Z') {
      ch = static_cast<char>(ch - 'A' + 'a');
    }

    if (ch != expected[index]) {
      return false;
    }
  }

  return true;
}

bool stylesheetLink(MarkupNode node) {
  if (node.name() != "link") {
    return false;
  }

  auto rel = node.attribute("rel");

  bool stylesheet{};

  while (!rel.empty()) {
    const auto first = rel.find_first_not_of(" \t\r\n\f");

    if (first == std::string_view::npos) {
      break;
    }

    rel.remove_prefix(first);

    const auto end = rel.find_first_of(" \t\r\n\f");
    const auto token = rel.substr(0, end);

    if (cssWord(token, "alternate")) {
      return false;
    }

    stylesheet = stylesheet || cssWord(token, "stylesheet");

    if (end == std::string_view::npos) {
      break;
    }

    rel.remove_prefix(end);
  }

  return stylesheet;
}

bool optionalStyleFailure(const ReaderError &error) {
  return error.code == ErrorCode::LIMIT_EXCEEDED || error.code == ErrorCode::INVALID_DOCUMENT;
}
} // namespace

MarkupOptions markupOptions(const Document &document, const Limits &limits) {
  MarkupOptions options;

  options.styles = {limits.maxStyleBytes, limits.maxStyleRules, limits.maxStyleSelectorBytes,
                    limits.maxStyleMatchSteps};
  options.maxStyleSheets = limits.maxStyleSheets;
  options.maxStyledNodes = limits.maxBlocks;

  const auto *language = syntax::bookLanguage(std::string_view(document.title).substr(0, MAX_BOOK_CONTEXT_BYTES));

  options.inferRubyParagraphs = language && language->name == "ruby";
  options.bookLanguage = language ? language->name : std::string_view{};

  return options;
}

PreparedStyles prepareMarkupStyles(MarkupNode root, MarkupNode body, const MarkupOptions &options) {
  PreparedStyles prepared;

  if (options.styles.maxBytes == 0 || options.styles.maxRules == 0 || options.styles.maxSelectorBytes == 0 ||
      options.styles.maxMatchSteps == 0 || options.maxStyleSheets == 0 || options.maxStyledNodes == 0) {
    return prepared;
  }

  CodeStyles styles(options.styles);
  std::size_t sheetCount{};
  const auto gather = [&](MarkupNode node) {
    if (!node.isSemanticElement()) {
      return true;
    }

    const auto type = node.attribute("type");

    if (!type.empty() && !cssWord(type, "text/css")) {
      return true;
    }

    const auto media = node.attribute("media");

    if (node.hasAttribute("disabled") || (!media.empty() && !cssWord(media, "all") && !cssWord(media, "screen"))) {
      return true;
    }

    const bool embedded = node.name() == "style";
    const bool linked = stylesheetLink(node) && bool(options.stylesheet);

    if (!embedded && !linked) {
      return true;
    }

    if (sheetCount == options.maxStyleSheets) {
      return false;
    }

    ++sheetCount;

    std::optional<std::string> source;

    if (embedded) {
      source = inlineStylesheet(node, options.styles.maxBytes);
    } else {
      // The loader enforces archive paths and expansion bounds outside the CSS catch.
      source = options.stylesheet(node.attribute("href"));
    }

    if (!source) {
      return false;
    }

    try {
      styles.append(*source);
    } catch (const ReaderError &error) {
      if (!optionalStyleFailure(error)) {
        throw;
      }

      return false;
    }

    return true;
  };

  if (!visitMarkup(root, gather)) {
    return prepared;
  }

  const auto evaluate = [&](MarkupNode node) {
    if (!node.isSemanticElement()) {
      return true;
    }

    const auto style = styles.evaluate(node);

    if (style.whiteSpace || style.monospace || style.firstLineIndent || style.spaceBefore || style.spaceAfter ||
        style.leftInset || style.rightInset) {
      if (prepared.size() == options.maxStyledNodes) {
        return false;
      }

      prepared.emplace(node.identity(), style);
    }

    return true;
  };

  try {
    if (!visitMarkup(body, evaluate)) {
      prepared.clear();
    }
  } catch (const ReaderError &error) {
    if (!optionalStyleFailure(error)) {
      throw;
    }

    prepared.clear();
  }

  return prepared;
}
} // namespace reader::formats
