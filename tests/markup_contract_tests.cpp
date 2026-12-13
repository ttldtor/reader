// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "code_styles.hpp"
#include "internal.hpp"
#include "markup_node.hpp"
#include <reader/syntax.hpp>

#include <functional>
#include <iostream>
#include <stdexcept>

namespace {
using namespace reader;
using namespace reader::formats;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void limit(const std::function<void()> &operation) {
  try {
    operation();
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::LIMIT_EXCEEDED, "Wrong shared-budget failure");
    return;
  }
  throw std::runtime_error("Shared work budget was not enforced");
}

void writerContracts() {
  Limits limits;
  Document document;
  BlockWriter writer(document, limits, limits.maxTextParagraphBytes);
  Span normal;
  Span bold;
  bold.bold = true;
  writer.text("  a \t", normal);
  writer.text("\nb ", bold);
  writer.text(" c", bold);
  writer.flush();
  const auto &paragraph = std::get<Paragraph>(document.blocks.at(0));
  check(paragraph.spans.size() == 2 && paragraph.spans[0].text == "a" && paragraph.spans[1].text == " b c" &&
          paragraph.spans[1].bold,
        "Style merging or cross-call whitespace changed");

  Document linked;
  const std::string text(16384, 'x');
  Span style;
  style.link = std::string(4096, 't');
  std::size_t work = 65536;
  BlockWriter linear(linked, limits, limits.maxTextParagraphBytes, &work);
  linear.text(text, style);
  linear.text(text, style);
  linear.flush();
  const auto &result = std::get<Paragraph>(linked.blocks.at(0));
  check(result.spans.size() == 1 && result.spans[0].text == text + text && result.spans[0].link == style.link,
        "Long linked text was split or copied incorrectly");
  check(work > 0, "Link comparison work grew with every text byte");

  work = 0;
  limit([&] {
    linear.text("x", style);
  });
}

void sharedOutputAdmission() {
  Limits limits;
  Document firstDocument;
  Document secondDocument;
  std::size_t remaining = 7;
  BlockWriter first(firstDocument, limits, limits.maxTextParagraphBytes, nullptr, &remaining);
  BlockWriter second(secondDocument, limits, limits.maxTextParagraphBytes, nullptr, &remaining);
  first.text("abcd", {});
  second.text("xyz", {});
  check(remaining == 0, "Writers did not share output admission");
  limit([&] {
    first.text("e", {});
  });
  first.flush();
  second.flush();
  check(std::get<Paragraph>(firstDocument.blocks.at(0)).spans[0].text == "abcd" &&
          std::get<Paragraph>(secondDocument.blocks.at(0)).spans[0].text == "xyz" && remaining == 0,
        "Rejected output mutated already admitted text or wrapped the shared counter");
}

void sharedStyleWork() {
  std::size_t work = 100000;
  CodeStyleLimits limits;
  limits.sharedWorkRemaining = &work;
  const auto before = work;
  CodeStyles first(limits);
  first.append("p { white-space: pre; }");
  const auto consumed = before - work;
  check(consumed > 0, "CSS did not charge shared work");
  work = consumed - 1;
  CodeStyles second(limits);
  limit([&] {
    second.append("p { white-space: pre; }");
  });
}

void fontFamilyContracts() {
  pugi::xml_document document;
  auto node = document.append_child("p");
  auto style = node.append_attribute("style");
  XmlNamespaces namespaces;
  CodeStyles styles;
  const auto checkFamily = [&](std::string_view family, bool expected) {
    const std::string css = "font-family: " + std::string(family);
    style.set_value(css.c_str());
    const auto result = styles.evaluate(MarkupNode(node, &namespaces, true));
    check(result.monospace == expected, "Font family classification failed");
  };

  checkFamily("monospace", true);
  checkFamily("'monospace'", false);
  checkFamily("Courier", true);
  checkFamily("cOuRiEr NeW", true);
  checkFamily("'Courier New'", true);
  checkFamily("Courier/**/ New", true);
  checkFamily("C\\6furier New", true);
  checkFamily("Courier Newer", false);
  checkFamily("Courier, serif", true);
  checkFamily("serif, 'Courier New'", true);
  checkFamily(std::string(4096, 'x'), false);

  styles.append("p { font-family: Courier !important; }");
  style.set_value("font-family: serif");
  check(styles.evaluate(MarkupNode(node, &namespaces, true)).monospace == true,
        "Important stylesheet font lost to inline declaration");
}

void monospaceMarkupContracts() {
  const std::string source =
    "<html xmlns='http://www.w3.org/1999/xhtml'><head>"
    "<style>.listing {font-family: 'Courier New'} .prose {font-family: Courier}</style></head><body>"
    "<p class='listing' id='code'>#include &lt;iostream&gt;<br/>int main() {<br/>    return 0;<br/>}</p>"
    "<p class='prose'><a href='#code'>Following prose.</a></p>"
    "<p class='prose'>An ordinary sentence about a quiet afternoon.</p></body></html>";
  const auto bytes = std::span(reinterpret_cast<const std::uint8_t *>(source.data()), source.size());
  const auto image = [](std::string_view) { return std::string{}; };

  for (const bool xhtml : {false, true}) {
    Limits limits;
    Document document;
    BlockWriter writer(document, limits);
    MarkupOptions options;
    options.bookLanguage = "cpp";

    if (xhtml) {
      appendXhtml(bytes, writer, image, "chapter.xhtml", limits, [](std::size_t) {}, options);
    } else {
      appendHtml(bytes, writer, image, "chapter.html", options);
    }

    writer.flush();
    check(document.blocks.size() == 3, "Monospace listing did not retain its block boundaries");
    const auto &listing = std::get<Paragraph>(document.blocks[0]);
    const auto &prose = std::get<Paragraph>(document.blocks[1]);
    const auto &plainProse = std::get<Paragraph>(document.blocks[2]);
    const auto textOf = [](const Paragraph &paragraph) {
      std::string result;
      for (const auto &span : paragraph.spans) {
        result += span.text;
      }
      return result;
    };
    const auto originalText = textOf(listing);
    const auto originalAnchors = document.anchors;
    const auto originalLink = prose.spans.at(0).link;
    const auto plainText = textOf(plainProse);
    const auto plainIsUnclassified = [](const Paragraph &paragraph) {
      if (paragraph.codeGroup != 0 || paragraph.preformatted) {
        return false;
      }

      for (const auto &span : paragraph.spans) {
        if (span.code || span.token != CodeToken::NONE) {
          return false;
        }
      }

      return true;
    };
    check(plainText == "An ordinary sentence about a quiet afternoon." && plainIsUnclassified(plainProse),
          "Unlinked monospace prose was classified as code");
    check(originalText == "#include <iostream>\nint main() {\n    return 0;\n}",
          "Monospace listing lost source whitespace");
    check(listing.codeGroup != 0 && listing.preformatted && prose.codeGroup == 0 &&
            textOf(prose) == "Following prose." && !originalLink.empty() && !originalAnchors.empty(),
          "Monospace code or prose classification changed");

    highlightCode(document);
    const auto &highlighted = std::get<Paragraph>(document.blocks[0]);
    bool token{};
    for (const auto &span : highlighted.spans) {
      token = token || span.token == CodeToken::KEYWORD || span.token == CodeToken::PREPROCESSOR ||
              span.token == CodeToken::NUMBER;
    }
    check(token && textOf(highlighted) == originalText && document.anchors == originalAnchors &&
            std::get<Paragraph>(document.blocks[1]).spans.at(0).link == originalLink &&
            textOf(std::get<Paragraph>(document.blocks[2])) == plainText &&
            plainIsUnclassified(std::get<Paragraph>(document.blocks[2])),
          "Highlighting lost code, source text, anchors or links");
  }
}

void authoredDecoratorMarkup() {
  const std::string html = "<pre id='source'><code class='language-kotlin'><span class='nd'>@Query</span>"
                           "(\"SELECT * FROM data\")</code></pre><p><a href='#source'>open</a></p>";
  const auto bytes = std::span(reinterpret_cast<const std::uint8_t *>(html.data()), html.size());
  Document document;
  Limits limits;
  BlockWriter writer(document, limits);

  appendHtml(
    bytes, writer,
    [](std::string_view) {
      return std::string{};
    },
    "chapter.html");
  writer.flush();

  const auto anchors = document.anchors;
  const auto link = std::get<Paragraph>(document.blocks.at(1)).spans.at(0).link;

  highlightCode(document);

  const auto &listing = std::get<Paragraph>(document.blocks.at(0));
  bool annotation{};
  std::string text;

  for (const auto &span : listing.spans) {
    text += span.text;

    if (span.text == "@Query") {
      annotation = span.authoredToken == CodeToken::ATTRIBUTE && span.token == CodeToken::ATTRIBUTE;
    }
  }

  check(annotation && text == "@Query(\"SELECT * FROM data\")" && document.anchors == anchors &&
          std::get<Paragraph>(document.blocks.at(1)).spans.at(0).link == link && !link.empty(),
        "Decorator highlighting changed source, navigation or author precedence");
}

void canonicalLinks() {
  Limits limits;
  Document document;
  BlockWriter writer(document, limits);
  MarkupOptions options;
  options.maxStyleSheets = 0;
  unsigned calls{};
  options.link = [&](std::string_view uri) {
    ++calls;
    check(uri == "ms-its:own.chm::/chapter.html#note", "Resolver received altered authored URI");
    return std::string("chapter.html#note");
  };
  const std::string html = "<p><a href='ms-its:own.chm::/chapter.html#note'>open <b>bold</b></a></p>";
  const auto append = [&](BlockWriter &output) {
    appendHtml(
      std::span(reinterpret_cast<const std::uint8_t *>(html.data()), html.size()), output,
      [](std::string_view) {
        return std::string{};
      },
      "index.html", options);
  };
  append(writer);
  writer.flush();
  check(calls == 1, "Canonical link resolver was not called once per authored link");
  for (const auto &span : std::get<Paragraph>(document.blocks.at(0)).spans) {
    check(span.link == "chapter.html#note", "Canonical link was escaped or inherited incorrectly");
  }

  Document fragments;
  BlockWriter restricted(fragments, limits);
  options.fragmentLinksOnly = true;
  append(restricted);
  restricted.flush();
  check(calls == 1 && std::get<Paragraph>(fragments.blocks.at(0)).spans[0].link.empty(),
        "Fragment-only policy was bypassed by custom resolver");

  Document bounded;
  std::size_t work = 32;
  BlockWriter output(bounded, limits, limits.maxTextParagraphBytes, &work);
  options.fragmentLinksOnly = false;
  options.sharedWorkRemaining = &work;
  options.link = [](std::string_view) {
    return std::string(128, 'x');
  };
  limit([&] {
    append(output);
  });
}
} // namespace

int main() {
  try {
    writerContracts();
    sharedOutputAdmission();
    sharedStyleWork();
    fontFamilyContracts();
    monospaceMarkupContracts();
    authoredDecoratorMarkup();
    canonicalLinks();
    std::cout << "Markup resolver, writer and cumulative-work contracts passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
