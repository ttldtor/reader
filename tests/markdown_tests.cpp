// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "../src/formats/internal.hpp"
#include "../src/formats/markdown.hpp"

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>

namespace {
using namespace reader;

void check(bool condition, const char *message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void rejects(const std::function<void()> &call, ErrorCode code = ErrorCode::LIMIT_EXCEEDED) {
  try {
    call();
  } catch (const ReaderError &error) {
    check(error.code == code, "Wrong Markdown error category");

    return;
  }

  throw std::runtime_error("Expected Markdown rejection");
}

Document parse(std::string_view text, const Limits &limits = {}) {
  auto document = formats::loadMarkdown(text, limits);

  formats::resolveBookLinks(document);
  formats::retainResolvedContents(document);

  return document;
}

std::string text(const Paragraph &paragraph) {
  std::string result;

  for (const auto &span : paragraph.spans) {
    result += span.text;
  }

  return result;
}

const Paragraph &paragraph(const Document &document, std::size_t index) {
  return std::get<Paragraph>(document.blocks.at(index));
}

std::string text(const Document &document, std::size_t index) {
  return text(paragraph(document, index));
}

void structure() {
  const auto document = parse("# Native *Markdown*\n\nHello **strong** and *soft* with `a  b`.\n\n"
                              "> quoted\n\n3. third\n4. fourth\n\n- [x] done\n- [ ] open\n");

  check(document.format == BookFormat::MARKDOWN, "Markdown format identity");
  check(paragraph(document, 0).heading == 1 && text(document, 0) == "Native Markdown", "Native heading");
  check(paragraph(document, 0).spans.back().italic, "Heading inline emphasis");
  check(text(document, 1) == "Hello strong and soft with a  b.", "Native Markdown delimiters removed");

  bool strong{};
  bool soft{};
  bool code{};

  for (const auto &span : paragraph(document, 1).spans) {
    strong = strong || (span.text.find("strong") != std::string::npos && span.bold);
    soft = soft || (span.text.find("soft") != std::string::npos && span.italic);
    code = code || (span.text.find("a  b") != std::string::npos && span.code);
  }

  check(strong && soft && code, "Owning authored inline styles");
  check(!paragraph(document, 1).preformatted && paragraph(document, 1).codeGroup == 0,
        "Inline code does not turn prose into a preformatted region");
  check(text(document, 2) == "> quoted", "Readable block quote");
  check(text(document, 3) == "3. third" && text(document, 4) == "4. fourth", "Ordered list starting index");
  check(text(document, 5) == "- [x] done" && text(document, 6) == "- [ ] open", "Readable task states");
}

void codeBlocks() {
  const auto document = parse("~~~c++ extra\n  int x = 1;\n\n\treturn x;\n~~~\n\n"
                              "    &amp; <literal>\n    second\n\n```\n````\n");

  check(document.blocks.size() == 3, "Complete fenced and indented regions");
  const auto &fenced = paragraph(document, 0);
  const auto &indented = paragraph(document, 1);

  check(text(fenced) == "  int x = 1;\n\n    return x;\n", "Fence content preserves whitespace and all lines");
  check(fenced.preformatted && fenced.codeGroup != 0 && !fenced.codeCandidate && fenced.codeLanguage == "c++",
        "Author code language and definite region");
  check(text(indented) == "&amp; <literal>\nsecond\n", "Indented code is literal with Markdown indentation removed");
  check(indented.codeGroup != 0 && indented.codeGroup != fenced.codeGroup && indented.codeLanguage.empty(),
        "Separate definite code groups");
  check(paragraph(document, 2).preformatted && text(document, 2).empty(), "Empty fence retained");

  const auto unfinished = parse("```rust\n  let x = 1;\n");

  check(text(unfinished, 0) == "  let x = 1;\n" && paragraph(unfinished, 0).codeLanguage == "rust",
        "Unclosed CommonMark fence remains a complete code region");
}

void entitiesAndLiteralHtml() {
  const auto document = parse("&amp;nbsp; &nbsp; &#x1F600; &#0; &unknown; `&amp;`\n\n"
                              "<script>alert('x')</script>\n\n<b>literal</b>\n");

  check(text(document, 0) == "&nbsp; \xc2\xa0 \xf0\x9f\x98\x80 \xef\xbf\xbd &unknown; &amp;",
        "References decode once; unknown names and inline code stay literal");
  check(text(document, 1) == "<script>alert('x')</script>" && text(document, 2) == "<b>literal</b>",
        "Raw HTML is visible literal text");
}

void headingsAndLinks() {
  std::string source = "# Mixed Title!\n\n## Mixed Title!\n\n## Mixed Title-1\n\n## Mixed Title!\n\n";

  source += "# \xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82\n\n";
  source += "[first](#mixed-title) [second](#mixed-title-1) [unicode](#%D0%9F%D1%80%D0%B8%D0%B2%D0%B5%D1%82) ";
  source += "[remote](https://example.org/) [other](other.md#mixed-title)\n";

  const auto document = parse(source);

  check(document.contents.size() == 5 && document.anchors.contains("#mixed-title") &&
          document.anchors.contains("#mixed-title-1") && document.anchors.contains("#mixed-title-1-1") &&
          document.anchors.contains("#mixed-title-2"),
        "Deterministic duplicate heading aliases avoid authored suffix collisions");

  for (const auto &entry : document.contents) {
    check(entry.target.starts_with("reader:markdown:heading:") && document.anchors.contains(entry.target) &&
            document.anchors.at(entry.target) < document.blocks.size(),
          "Contents use safe generated targets");
  }

  unsigned activeLinks{};

  for (const auto &span : paragraph(document, 5).spans) {
    if (!span.link.empty()) {
      check(document.anchors.contains(span.link), "Literal and percent-encoded fragments resolve");
      ++activeLinks;
    }

    if (span.text == "remote" || span.text == "other") {
      check(span.link.empty(), "External and cross-document links are visible but inactive");
    }
  }

  check(activeLinks == 3, "Only three local links are interactive");
}

void imagesAndOwnership() {
  std::string source = "before ![an *image* &amp; more](images/pic%20one.png) after\n\n"
                       "![remote](https://example.org/pic.png)\n";
  auto document = parse(source);

  source.assign(source.size(), 'x');
  check(document.resources.empty() && document.blocks.size() == 4, "All images remain deferred without resource I/O");
  check(text(document, 0) == "before" && text(document, 2) == "after", "Inline image preserves adjacent paragraphs");

  const auto &image = std::get<ImageBlock>(document.blocks.at(1));
  const auto &remote = std::get<ImageBlock>(document.blocks.at(3));

  check(image.resource == "images/pic%20one.png" && image.alternative == "an image & more",
        "Owned URI and decoded plain alt survive source destruction");
  check(remote.resource == "https://example.org/pic.png" && remote.alternative == "remote",
        "Remote image remains a deferred placeholder for outer fallback policy");

  const auto headingImage = parse("# ![Title](cover.png)\n");

  check(headingImage.contents.size() == 1 && headingImage.contents.front().title == "Title" &&
          headingImage.anchors.at(headingImage.contents.front().target) == 0,
        "Image-only heading contents target remains valid");
}

void footnotes() {
  const auto document = parse("A[^note] again[^note]. Undefined[^missing].\n\n"
                              "[^unused]: omitted\n\n[^note]: A *rich* note &amp; text.\n");

  check(document.blocks.size() == 2 && text(document, 0) == "A[1] again[1]. Undefined[^missing].",
        "Actual MD4C footnote extension and undefined-label fallback");
  check(text(document, 1) == "[1] A rich note & text. [back 1] [back 2]", "Referenced note with backlinks only");
  check(document.anchors.contains("reader:markdown:note:1") && document.anchors.contains("reader:markdown:ref:1:1") &&
          document.anchors.contains("reader:markdown:ref:1:2"),
        "Collision-proof owning note/reference anchors");

  unsigned links{};

  for (const auto &block : document.blocks) {
    for (const auto &span : std::get<Paragraph>(block).spans) {
      if (!span.link.empty()) {
        check(document.anchors.contains(span.link), "Every note and backlink resolves");
        ++links;
      }
    }
  }

  check(links == 4, "Two references and two backlinks");
}

void tablesAndBreaks() {
  const auto table = parse("| Name | Value |\n| :--- | ---: |\n| alpha | **one** |\n");

  check(table.blocks.size() == 2 && text(table, 0) == "Name | Value" && text(table, 1) == "alpha | one",
        "Tables use readable row fallback");
  check(paragraph(table, 0).spans.front().bold, "Table header emphasis");

  const auto breaks = parse("a\nb  \nc\\\nd\n");

  check(breaks.blocks.size() == 3 && text(breaks, 0) == "a b" && text(breaks, 1) == "c" && text(breaks, 2) == "d" &&
          !paragraph(breaks, 0).preformatted && !paragraph(breaks, 1).preformatted,
        "Soft breaks reflow and hard breaks separate ordinary paragraphs");
  check(text(parse("[unterminated *plain\n"), 0) == "[unterminated *plain", "Malformed Markdown remains readable");
}

void bounds() {
  Limits limits;

  limits.maxTextParagraphBytes = 5;
  check(text(parse("&NotEqualTilde;", limits), 0) == "\xe2\x89\x82\xcc\xb8", "Exact decoded entity fit");
  limits.maxTextParagraphBytes = 4;
  rejects([&] {
    parse("&NotEqualTilde;", limits);
  });
  limits.maxTextParagraphBytes = 3;
  check(text(parse("abc", limits), 0) == "abc", "Exact paragraph fit");
  rejects([&] {
    parse("abcd", limits);
  });
  rejects([&] {
    parse("**ab** *cd*", limits);
  });
  rejects([&] {
    parse("![abcd](x)", limits);
  });
  rejects([&] {
    parse("```\nabcd\n```", limits);
  });
  limits = {};
  limits.maxExpandedBytes = 3;
  check(text(parse("abc", limits), 0) == "abc", "Exact source/output budget");
  rejects([&] {
    parse("abcd", limits);
  });
  limits = {};
  limits.maxExpandedBytes = 48;
  rejects([&] {
    parse("# A\n", limits);
  });
  limits = {};
  limits.maxBlocks = 1;
  rejects([&] {
    parse("one\n\ntwo", limits);
  });
  rejects([&] {
    parse("# title", limits);
  });
  limits.maxBlocks = 0;
  rejects([&] {
    parse("", limits);
  });
  limits = {};

  std::string deep;

  for (unsigned index = 0; index < 260; ++index) {
    deep += "> ";
  }

  deep += "deep";
  rejects([&] {
    parse(deep);
  });

  std::string longHint = "```" + std::string(129, 'a') + "\nx\n```";

  rejects([&] {
    parse(longHint);
  });

  std::string longParagraph(limits.maxTextParagraphBytes, 'a');
  const auto owned = parse(longParagraph);

  longParagraph.clear();
  check(text(owned, 0).size() == limits.maxTextParagraphBytes, "Default paragraph bound and owning text");
  longParagraph.assign(limits.maxTextParagraphBytes + 1, 'a');
  rejects([&] {
    parse(longParagraph);
  });
}
} // namespace

int main() {
  try {
    structure();
    codeBlocks();
    entitiesAndLiteralHtml();
    headingsAndLinks();
    imagesAndOwnership();
    footnotes();
    tablesAndBreaks();
    bounds();
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
