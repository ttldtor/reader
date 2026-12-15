// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "code_styles.hpp"
#include "internal.hpp"
#include "markup_node.hpp"
#include <reader/syntax.hpp>

#include <cmath>
#include <functional>
#include <iostream>
#include <source_location>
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

void paragraphStyleContracts() {
  const auto near = [](std::optional<double> actual, double expected,
                       std::source_location location = std::source_location::current()) {
    if (!actual || !std::isfinite(*actual) || std::abs(*actual - expected) >= 1e-9)
      throw std::runtime_error(
        "Publisher paragraph metric changed: actual=" + (actual ? std::to_string(*actual) : "<unset>") +
        " expected=" + std::to_string(expected) + " at line " + std::to_string(location.line()));
  };
  pugi::xml_document xml;
  auto node = xml.append_child("p");
  node.append_attribute("id") = "chosen";
  auto inlineStyle = node.append_attribute("style");
  XmlNamespaces namespaces;
  CodeStyles styles;
  styles.append("p { text-indent: 1.25em; margin: .75em 0; }"
                "#chosen { text-indent: 5% !important; margin-bottom: 32px; }");
  auto value = styles.evaluate(MarkupNode(node, &namespaces, true));
  near(value.firstLineIndent, .05);
  near(value.spaceBefore, .75);
  near(value.spaceAfter, 2);
  inlineStyle.set_value("text-indent:0; margin-top:0; margin-bottom:12pt");
  value = styles.evaluate(MarkupNode(node, &namespaces, true));
  near(value.firstLineIndent, .05);
  near(value.spaceBefore, 0);
  near(value.spaceAfter, 1);
  inlineStyle.set_value("text-indent:-2ch !important; margin:0 !important");
  value = styles.evaluate(MarkupNode(node, &namespaces, true));
  near(value.firstLineIndent, -1.0 / 45);
  near(value.spaceBefore, 0);
  near(value.spaceAfter, 0);

  CodeStyles unsupported;
  inlineStyle.set_value("text-indent:calc(1em + 2px); margin-top:-1em; margin-bottom:10%");
  value = unsupported.evaluate(MarkupNode(node, &namespaces, true));
  check(!value.firstLineIndent && !value.spaceBefore && !value.spaceAfter,
        "Unsupported paragraph lengths acquired fabricated geometry");
  inlineStyle.set_value("text-indent:2em hanging; margin: auto");
  value = unsupported.evaluate(MarkupNode(node, &namespaces, true));
  check(!value.firstLineIndent && !value.spaceBefore && !value.spaceAfter,
        "Unsupported hanging/auto request acquired fabricated geometry");

  const std::string source =
    "<html xmlns='http://www.w3.org/1999/xhtml'><head>"
    "<link rel='stylesheet' href='book.css'/></head><body>"
    "<p id='start'>First <b>bold</b> paragraph.</p><p><a href='#start'>Second paragraph.</a></p>"
    "<img src='picture.png' alt='picture'/><p class='zero'>Reset paragraph.</p>"
    "<div style='text-indent:10%;margin-top:9em'><section>Inherited indent.</section></div>"
    "<pre>  code\n    next</pre></body></html>";
  const auto bytes = std::span(reinterpret_cast<const std::uint8_t *>(source.data()), source.size());

  for (const bool xhtml : {false, true}) {
    Limits limits;
    Document document;
    BlockWriter writer(document, limits);
    MarkupOptions options;
    unsigned calls{};
    options.stylesheet = [&](std::string_view href) {
      check(href == "book.css", "Linked paragraph CSS path changed");
      ++calls;
      return std::string("p {text-indent:1.25em; margin-top:.75em; margin-bottom:.75em}"
                         ".zero {text-indent:0; margin:0}");
    };
    const auto image = [](std::string_view) {
      return std::string("picture.png");
    };
    if (xhtml)
      appendXhtml(
        bytes, writer, image, "chapter.xhtml", limits,
        [](std::size_t) {
        },
        options);
    else
      appendHtml(bytes, writer, image, "chapter.html", options);
    writer.flush();
    check(calls == 1 && document.blocks.size() == 6, "Paragraph styling changed content boundaries");
    const auto &first = std::get<Paragraph>(document.blocks[0]);
    const auto &second = std::get<Paragraph>(document.blocks[1]);
    const auto &reset = std::get<Paragraph>(document.blocks[3]);
    const auto &inherited = std::get<Paragraph>(document.blocks[4]);
    const auto &code = std::get<Paragraph>(document.blocks[5]);
    near(first.geometry.firstLineIndent, 1.25 / 45);
    near(first.geometry.spaceBefore, .75);
    near(first.geometry.spaceAfter, 0);
    near(second.geometry.spaceBefore, .75);
    near(second.geometry.spaceAfter, .75); // Image interrupts margin collapsing.
    check(reset.geometry == ParagraphGeometry{}, "Zero paragraph reset failed across an image");
    near(inherited.geometry.firstLineIndent, .1);
    near(inherited.geometry.spaceBefore, 0); // A parent's block margins are not inherited.
    near(code.geometry.firstLineIndent, 0);  // Sibling indentation does not leak.
    check(first.spans.size() == 3 && first.spans[0].text == "First" && first.spans[1].bold &&
            first.spans[2].text == " paragraph.",
          "Paragraph CSS altered text or inline styles");
    check(second.spans[0].link.ends_with("#start") && !document.anchors.empty(),
          "Paragraph CSS altered links or anchors");
    check(code.preformatted && code.spans[0].text == "  code\n    next", "Paragraph CSS altered preformatted source");
  }

  // Ordinary non-markup writer users retain their original additive spacing.
  Limits limits;
  Document document;
  BlockWriter writer(document, limits);
  writer.paragraph(0, {}, false, {.spaceAfter = .75});
  writer.text("one", {});
  writer.flush();
  writer.paragraph(0, {}, false, {.spaceBefore = .75});
  writer.text("two", {});
  writer.flush();
  near(std::get<Paragraph>(document.blocks[0]).geometry.spaceAfter, .75);
  near(std::get<Paragraph>(document.blocks[1]).geometry.spaceBefore, .75);
}

void paragraphStyleBoundaries() {
  pugi::xml_document xml;
  auto node = xml.append_child("p");
  auto inlineStyle = node.append_attribute("style");
  XmlNamespaces namespaces;
  CodeStyles styles;
  styles.append("p {text-indent:1em}");
  const auto near = [](std::optional<double> actual, double expected) {
    check(actual && std::abs(*actual - expected) < 1e-9, "Paragraph CSS boundary metric changed");
  };
  const auto evaluate = [&](const char *css) {
    inlineStyle.set_value(css);
    return styles.evaluate(MarkupNode(node, &namespaces, true));
  };
  for (const auto css : {"margin:1em 2em 3em", "margin:1em 2em 3em 4em"}) {
    const auto value = evaluate(css);
    near(value.spaceBefore, 1);
    near(value.spaceAfter, 3);
  }
  auto value = evaluate("margin:.75em 0; text-indent:0");
  near(value.spaceBefore, .75);
  near(value.spaceAfter, .75);
  near(value.firstLineIndent, 0);
  for (const auto css : {"text-indent:1rem", "text-indent:16px", "text-indent:12pt", "text-indent:2ch"})
    near(evaluate(css).firstLineIndent, 1.0 / 45);
  near(evaluate("margin-top:2ch; margin-bottom:1rem").spaceBefore, 1);
  near(evaluate("margin-top:2ch; margin-bottom:1rem").spaceAfter, 1);
  near(evaluate("text-indent:0px; margin:0em").firstLineIndent, 0);

  std::size_t remaining = 10000;
  CodeStyleLimits bounds;
  bounds.sharedWorkRemaining = &remaining;
  CodeStyles metered(bounds);
  inlineStyle.set_value("text-indent:1em");
  remaining = std::string_view(inlineStyle.value()).size();
  limit([&] {
    metered.evaluate(MarkupNode(node, &namespaces, true));
  });

  const std::string html = "<style>p {text-indent:1em; margin:1em}</style>"
                           "<div style='text-indent:10%'><p style='text-indent:0'>reset</p></div>"
                           "<p>next</p>";
  const auto bytes = std::span(reinterpret_cast<const std::uint8_t *>(html.data()), html.size());
  for (int mode = 0; mode != 4; ++mode) {
    Limits limits;
    Document document;
    BlockWriter writer(document, limits);
    MarkupOptions options;
    std::size_t work = 0;
    if (mode == 1)
      options.maxStyledNodes = 1;
    if (mode == 2)
      options.styles.maxMatchSteps = 1;
    if (mode == 3)
      options.styles.sharedWorkRemaining = &work;
    appendHtml(
      bytes, writer,
      [](std::string_view) {
        return std::string{};
      },
      {}, options);
    writer.flush();
    check(document.blocks.size() == 2, "Optional paragraph CSS fallback changed semantic blocks");
    const auto &first = std::get<Paragraph>(document.blocks[0]);
    const auto &second = std::get<Paragraph>(document.blocks[1]);
    check(first.spans[0].text == "reset" && second.spans[0].text == "next",
          "Optional paragraph CSS fallback changed semantic text");
    if (mode == 0) {
      near(first.geometry.firstLineIndent, 0); // Explicit zero overrides inherited nonzero indent.
      near(second.geometry.firstLineIndent, 1.0 / 45);
    } else {
      check(first.geometry == ParagraphGeometry{} && second.geometry == ParagraphGeometry{},
            "Optional paragraph CSS fallback leaked partially evaluated geometry");
    }
  }

  // A non-markup paragraph on the same writer interrupts markup margin collapse.
  Limits limits;
  Document document;
  BlockWriter writer(document, limits);
  for (const bool markup : {true, false, true}) {
    writer.paragraph(0, {}, false, {.spaceBefore = .75, .spaceAfter = .75}, markup);
    writer.text("one", {});
    writer.flush();
  }
  for (const auto &block : document.blocks) {
    const auto &geometry = std::get<Paragraph>(block).geometry;
    near(geometry.spaceBefore, .75);
    near(geometry.spaceAfter, .75);
  }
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
    paragraphStyleContracts();
    paragraphStyleBoundaries();
    canonicalLinks();
    std::cout << "Markup resolver, writer and cumulative-work contracts passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
