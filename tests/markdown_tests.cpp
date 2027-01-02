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
  check(text(document, 2) == "quoted" && paragraph(document, 2).quoteDepth == 1, "Structured block quote");
  check(text(document, 3) == "third" && paragraph(document, 3).listMarker == "3. " &&
          paragraph(document, 4).listMarker == "4. ",
        "Ordered list starting index");
  check(paragraph(document, 5).listMarker == "- [x] " && paragraph(document, 6).listMarker == "- [ ] ",
        "Task states remain display metadata");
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
  source += "[remote](https://example.org/) [other](other.md#mixed-title) [missing](#missing) "
            "[**bold**](https://example.org/bold) [`code`](../code.md) [reference][ref]\n\n"
            "[ref]: ../reference.md\n";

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

  unsigned localLinks{};
  unsigned preservedLinks{};
  bool missingLink{};

  for (const auto &span : paragraph(document, 5).spans) {
    const auto label = std::string_view(span.text).substr(span.text.find_first_not_of(' '));

    if (label == "first" || label == "second" || label == "unicode") {
      check(document.anchors.contains(span.link), "Literal and percent-encoded fragments resolve");
      ++localLinks;
    } else if (label == "remote" || label == "other" || label == "bold" || label == "code" || label == "reference") {
      const auto expected = label == "remote"  ? "https://example.org/"
                            : label == "other" ? "other.md#mixed-title"
                            : label == "bold"  ? "https://example.org/bold"
                            : label == "code"  ? "../code.md"
                                               : "../reference.md";
      check(span.link == expected && span.underline, "External and relative destinations remain styled and owned");
      if (label == "bold")
        check(span.bold, "Link preserves bold label");
      if (label == "code")
        check(span.code, "Link preserves code label");
      ++preservedLinks;
    } else if (label == "missing") {
      missingLink = true;
      check(span.link.starts_with('#') && !document.anchors.contains(span.link),
            "Missing local fragment stays an unresolved local anchor");
    }
  }

  check(localLinks == 3 && preservedLinks == 5 && missingLink,
        "Local, external, relative and reference links are retained");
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
        "Native footnote numbering and undefined-label fallback");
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

void footnoteContinuation() {
  for (const auto *indent : {"", "  ", "    ", "\t"}) {
    const auto source = std::string("Text[^n] again[^n].\n\n[^n]: First.\n") + indent + "Second.\n";
    const auto note = parse(source);

    check(note.blocks.size() == 2 && text(note, 1) == "[1] First. Second. [back 1] [back 2]" &&
            paragraph(note, 1).sourceByteOffset == source.find("First."),
          "A continued footnote retains the whole paragraph and both return links");
  }

  const std::string source = "Text[^1].\n\n[^1]:\nContinuation.\n";
  const auto emptyFirst = parse(source);

  check(emptyFirst.blocks.size() == 2 && text(emptyFirst, 1) == "[1] Continuation. [back 1]" &&
          paragraph(emptyFirst, 1).sourceByteOffset == source.find("Continuation."),
        "An empty first line must not separate the text from its note");

  const auto following = parse("A[^a] B[^b] [target]\n\n[^a]: One\ncontinued\n[^b]: Two\n[target]: #end\n# end\n");
  check(following.blocks.size() == 4 && text(following, 0) == "A[1] B[2] target" && text(following, 1) == "end" &&
          text(following, 2) == "[1] One continued [back 1]" && text(following, 3) == "[2] Two [back 1]",
        "Adjacent definitions and headings stop lazy continuation");

  const auto inlineLink = parse("Text[^n]\n\n[^n]: First\n[link](url \"x]:y\") rest\n");
  check(inlineLink.blocks.size() == 2 && text(inlineLink, 1) == "[1] First link rest [back 1]",
        "A colon inside a link title does not introduce a new definition");

  const auto paragraphBreak = parse("Text[^a]\n\n[^a]: First\n\n    Second\n\nBody\n");
  check(paragraphBreak.blocks.size() == 4 && text(paragraphBreak, 1) == "Body" &&
          text(paragraphBreak, 2) == "[1] First" && text(paragraphBreak, 3) == "Second [back 1]",
        "Blank lines keep indented note paragraphs and separate following prose");
}

void tableAdmission() {
  const auto mismatch = parse("Name | Price | Term\n--- | ---\nA | B | C\n");
  check(mismatch.blocks.size() == 1 && text(mismatch, 0) == "Name | Price | Term --- | --- A | B | C" &&
          paragraph(mismatch, 0).tableCells.empty(),
        "A mismatched header must not lose canonical text or searchable columns");
  const auto lead = parse("Intro\nName | Price\n--- | ---\nA | B | C\n");
  check(lead.blocks.size() == 1 && text(lead, 0) == "Intro Name | Price --- | --- A | B | C" &&
          paragraph(lead, 0).sourceByteOffset == 0,
        "An apparent table inside a paragraph keeps the text and original source start");
  const auto valid = parse("Intro\n\nA \\| B | [link](x \"a|b\")\n-- | --\nC | D\n");
  check(valid.blocks.size() == 3 && paragraph(valid, 1).tableCells.size() == 2 &&
          text(valid, 1) == "A | B | link" && text(valid, 2) == "C | D" && paragraph(valid, 1).sourceByteOffset == 7,
        "A real table handles escaped pipes, link titles and source offsets");
}

void tablesAndBreaks() {
  std::string wideHeader;
  std::string separator;
  for (int i = 0; i < 160; ++i) {
    wideHeader += "| x ";
    separator += "| -- ";
  }
  const auto wide = parse(wideHeader + "|\n" + separator + "|\nshort row\n");
  check(paragraph(wide, 0).tableCells.size() == 160 && paragraph(wide, 1).tableCells.size() == 160,
        "Wide tables and short rows retain the separator's column count");
  Limits columns;
  columns.maxExpandedBytes = 1024 * 1024;
  std::string tooWide;
  for (int i = 0; i < 70000; ++i) {
    tooWide += "|-";
  }
  rejects([&] {
    parse("header\n" + tooWide + "|\n", columns);
  });
  const auto linked = parse("name | value\n-- | --\n[x](abc \"title|text\") | y\n");
  check(text(linked, 1) == "x | y" && paragraph(linked, 1).spans.front().link == "abc",
        "Pipes in link titles do not truncate the row");
  const auto pipes = parse("| Flag | Description |\n| --- | --- |\n"
                           "| `one|two` | keep the tail |\n"
                           "| ``a`|b`` | escaped \\| pipe |\n"
                           "| `unclosed | another cell |\n");
  check(text(pipes, 1) == "one|two | keep the tail" && text(pipes, 2) == "a`|b | escaped | pipe" &&
          text(pipes, 3) == "`unclosed | another cell",
        "Only matched code spans protect table delimiters");
  check(text(parse("intro\n" + std::string(200, '|') + " prose\n"), 0).ends_with(" prose"),
        "Pipe-heavy prose is not a table delimiter row");

  const auto table = parse("| Name | Value |\n| :--- | ---: |\n| alpha | **one** |\n");

  check(table.blocks.size() == 2 && text(table, 0) == "Name | Value" && text(table, 1) == "alpha | one",
        "Tables retain canonical row text for search and copying");
  check(paragraph(table, 0).spans.front().bold, "Table header emphasis");
  const auto &header = paragraph(table, 0);
  const auto &row = paragraph(table, 1);

  check(header.tableHeader && !row.tableHeader && header.tableGroup != 0 && row.tableGroup == header.tableGroup,
        "Rows retain table identity and header role");
  check(header.tableCells.size() == 2 && header.tableCells[0].begin == 0 && header.tableCells[0].end == 4 &&
          header.tableCells[1].begin == 7 && header.tableCells[1].end == 12 &&
          header.tableCells[0].alignment == Alignment::LEFT && header.tableCells[1].alignment == Alignment::RIGHT,
        "Authored cell boundaries exclude canonical separators and retain alignment");

  const auto breaks = parse("a\nb  \nc\\\nd\n");

  check(breaks.blocks.size() == 3 && text(breaks, 0) == "a b" && text(breaks, 1) == "c" && text(breaks, 2) == "d" &&
          !paragraph(breaks, 0).preformatted && !paragraph(breaks, 1).preformatted,
        "Soft breaks reflow and hard breaks separate ordinary paragraphs");
  check(text(parse("[unterminated *plain\n"), 0) == "[unterminated *plain", "Malformed Markdown remains readable");
}

void tableSpacing() {
  const auto opening = parse("| A | B |\n| -- | -- |\n| a | b |\n");

  check(paragraph(opening, 0).geometry.spaceBefore == 0 && paragraph(opening, 1).geometry.spaceBefore == 0,
        "Opening table and its body have no extra gap");

  const auto prose = parse("Introduction.\n\n| A | B |\n| -- | -- |\n| a | b |\n");

  check(paragraph(prose, 1).geometry.spaceBefore == 1 && paragraph(prose, 2).geometry.spaceBefore == 0,
        "A table after prose has one separator before its header");

  const auto heading = parse("# Heading\n\n| A | B |\n| -- | -- |\n");

  check(paragraph(heading, 0).geometry.spaceAfter == 1 && paragraph(heading, 1).geometry.spaceBefore == 0,
        "A heading and table share their separator");

  const auto nested = parse("> outer\n>\n> > | A | B |\n> > | -- | -- |\n> > | a | b |\n");

  check(paragraph(nested, 0).geometry.spaceAfter == 1 && paragraph(nested, 1).geometry.spaceBefore == 0 &&
          paragraph(nested, 1).quoteDepth == 2 && paragraph(nested, 2).geometry.spaceBefore == 0,
        "A nested quote table starts its guide on the header row");

  const auto list = parse("- intro\n\n  | A | B |\n  | -- | -- |\n  | a | b |\n");

  check(paragraph(list, 1).geometry.spaceBefore == 1 && paragraph(list, 1).listIndent == 2 &&
          paragraph(list, 2).geometry.spaceBefore == 0,
        "A list table retains its indent and a single separator");
}

void tableAndImageBoundaries() {
  const auto document = parse("Before.\n\n![plot](plot.png)\n\nAfter.\n\n"
                              "| A | B |\n| -- | -- |\n| a | b |\n\nTail.\n");

  check(document.blocks.size() == 6 && std::holds_alternative<ImageBlock>(document.blocks[1]),
        "Block spacing must not insert synthetic paragraphs or alter image identity");
  check(paragraph(document, 0).geometry.spaceAfter == 1 && paragraph(document, 2).geometry.spaceBefore == 1,
        "Text before and after an image must have one blank row");
  check(paragraph(document, 3).geometry.spaceBefore == 1 && paragraph(document, 4).geometry.spaceBefore == 0 &&
          paragraph(document, 4).geometry.spaceAfter == 0 && paragraph(document, 5).geometry.spaceBefore == 1,
        "A whole table is separated from prose without spacing its internal rows");

  const auto heading = parse("# Heading\n\n![plot](plot.png)\n\n## After\n");

  check(paragraph(heading, 0).geometry.spaceAfter == 1 && paragraph(heading, 2).geometry.spaceBefore == 1,
        "Heading and image boundaries share one separator");

  const auto tableImage = parse("| A | B |\n| -- | -- |\n| a | b |\n\n![plot](plot.png)\n\nAfter.\n");

  check(tableImage.blocks.size() == 4 && paragraph(tableImage, 1).geometry.spaceAfter == 1 &&
          paragraph(tableImage, 3).geometry.spaceBefore == 1,
        "The final table row owns spacing before an adjacent image");

  const auto quote = parse("| A | B |\n| -- | -- |\n| a | b |\n\n> After.\n");

  check(paragraph(quote, 1).geometry.spaceAfter == 1 && paragraph(quote, 2).geometry.spaceBefore == 0,
        "A table owns the separator before a newly entered quote");
  check(parse("![plot](plot.png)\n").blocks.size() == 1,
        "An image-only document must retain its original single block");
}

void containersAndTableCells() {
  const auto document =
    parse("> outer\n>\n> > nested\n\n"
          "9. first\n\n   continuation\n\n   - child\n\n     child continuation\n\n   parent again\n10. next\n");

  check(paragraph(document, 0).quoteDepth == 1 && paragraph(document, 1).quoteDepth == 2,
        "Nested quote depth belongs to every paragraph");
  check(paragraph(document, 2).listMarker == "9. " && paragraph(document, 2).listIndent == 3 &&
          paragraph(document, 3).listMarker.empty() && paragraph(document, 3).listIndent == 3,
        "Loose item continuation retains hanging indent without repeating marker");
  check(paragraph(document, 4).listMarker == "- " && paragraph(document, 4).listIndent == 5 &&
          paragraph(document, 5).listMarker.empty() && paragraph(document, 5).listIndent == 5 &&
          paragraph(document, 6).listIndent == 3 && paragraph(document, 6).listMarker.empty(),
        "Leaving nested list restores parent item continuation");
  check(paragraph(document, 7).listMarker == "10. " && paragraph(document, 7).listIndent == 4,
        "Marker widths grow across 9 to 10");

  const auto tables = parse("# target\n\n| A | B | C |\n| :-- | :-: | --: |\n"
                            "| | [**linked**](#target) | ![cover](cover.png) |\n\n"
                            "| X | Y |\n| -- | -- |\n| x | y |\n");
  const auto &empty = paragraph(tables, 2);

  check(empty.tableCells.size() == 3 && empty.tableCells[0].begin == empty.tableCells[0].end &&
          empty.tableCells[1].alignment == Alignment::CENTER && empty.tableCells[2].alignment == Alignment::RIGHT,
        "Empty cells and authored center/right alignments remain structured");
  check(text(empty) == " | linked | cover" && empty.spans[1].bold && !empty.spans[1].link.empty(),
        "Cell ranges preserve styled links and image alternatives without splitting rows");
  check(paragraph(tables, 3).tableGroup != empty.tableGroup, "Separate tables receive separate identities");

  const auto controls = parse("| A | B |\n| -- | -- |\n| a&#x85;b | c |\n");
  const auto &control = paragraph(controls, 1);

  check(control.tableCells[0].end == 3 && control.tableCells[1].begin == 6 && control.tableCells[1].end == 7,
        "Cell ranges use sanitized canonical bytes even for decoded C1 controls");

  Limits limits;

  limits.maxBlocks = 3;
  rejects([&] {
    parse("| A | B |\n| -- | -- |\n| | |\n", limits);
  });
  limits.maxBlocks = 4;
  check(parse("| A | B |\n| -- | -- |\n| | |\n", limits).blocks.size() == 2,
        "Empty table cells count toward the cumulative structural limit");
  limits.maxExpandedBytes = sizeof(TableCell) * 2 - 1;
  rejects([&] {
    parse("| A | B |\n| -- | -- |\n", limits);
  });
}

void containerOrderAndListSpacing() {
  const auto quoteList = parse("> - same\n");
  const auto listQuote = parse("- > same\n");
  const auto &outerQuote = paragraph(quoteList, 0);
  const auto &outerList = paragraph(listQuote, 0);

  check(outerQuote.quoteDepth == 1 && outerQuote.quoteIndents == std::vector<unsigned>{0} &&
          outerQuote.listMarkerOffset == 2 && outerQuote.listIndent == 2,
        "Quote around list keeps the bar before the marker");
  check(outerList.quoteDepth == 1 && outerList.quoteIndents == std::vector<unsigned>{2} &&
          outerList.listMarkerOffset == 0 && outerList.listIndent == 2,
        "List around quote keeps the marker before the bar");

  const auto mixed = parse("> - first\n>\n>   > inner\n>\n>   parent\n>\n> - second\n");

  check(paragraph(mixed, 1).quoteIndents == std::vector<unsigned>({0, 2}) && paragraph(mixed, 1).listMarker.empty() &&
          paragraph(mixed, 2).quoteIndents == std::vector<unsigned>{0} && paragraph(mixed, 2).listIndent == 2 &&
          paragraph(mixed, 2).listMarker.empty() && paragraph(mixed, 3).listMarkerOffset == 2,
        "Container exits restore parent quote offsets and item continuation");

  const auto tight = parse("- first\n- second\n");
  const auto loose = parse("- first\n\n- second\n\n  continuation\n");

  check(paragraph(tight, 0).geometry.spaceBefore == 0 && paragraph(tight, 1).geometry.spaceBefore == 0 &&
          paragraph(loose, 0).geometry.spaceBefore == 0 && paragraph(loose, 1).geometry.spaceBefore == 1 &&
          paragraph(loose, 2).geometry.spaceBefore == 1,
        "Loose siblings and continuation paragraphs separate; tight siblings remain contiguous");

  const auto nestedTight = parse("- parent\n\n  - child one\n  - child two\n\n  parent again\n");
  const auto nestedLoose = parse("- parent\n  - child one\n\n  - child two\n- next parent\n");

  check(paragraph(nestedTight, 1).geometry.spaceBefore == 1 && paragraph(nestedTight, 2).geometry.spaceBefore == 0 &&
          paragraph(nestedTight, 3).geometry.spaceBefore == 1,
        "Nested tight list does not inherit loose sibling spacing");
  check(paragraph(nestedLoose, 1).geometry.spaceBefore == 0 && paragraph(nestedLoose, 2).geometry.spaceBefore == 1 &&
          paragraph(nestedLoose, 3).geometry.spaceBefore == 0,
        "Nested loose list does not make tight parent siblings loose");

  const auto hardBreak = parse("- first  \n  next line\n\n- second\n");

  check(paragraph(hardBreak, 1).geometry.spaceBefore == 0 && paragraph(hardBreak, 2).geometry.spaceBefore == 1,
        "Hard line breaks inside loose items do not introduce paragraph spacing");

  Limits limits;

  limits.maxExpandedBytes = 2 * sizeof(unsigned);
  rejects([&] {
    parse("> > x", limits);
  });
}

void headingAndContainerRhythm() {
  const auto headings = parse("# Title\n\nText.\n\n## Section\n\nBody.\n\n### Detail\n");

  check(paragraph(headings, 0).alignment == Alignment::CENTER && paragraph(headings, 0).geometry.spaceBefore == 0 &&
          paragraph(headings, 0).geometry.spaceAfter == 1,
        "Opening title is centered and separated from its body");
  check(paragraph(headings, 2).alignment == Alignment::LEFT && paragraph(headings, 2).geometry.spaceBefore == 1 &&
          paragraph(headings, 2).geometry.spaceAfter == 1 && paragraph(headings, 4).alignment == Alignment::LEFT,
        "Subheadings have left alignment and surrounding separation");

  const auto adjacent = parse("# Title\n\n## Section\n\n> ### Quoted heading\n");

  check(paragraph(adjacent, 1).geometry.spaceBefore == 0 && paragraph(adjacent, 2).geometry.spaceBefore == 0 &&
          paragraph(adjacent, 2).alignment == Alignment::LEFT,
        "Adjacent heading gaps do not stack and container headings remain left aligned");

  const auto quotes = parse("intro\n\n> outer\n>\n> > inner\n>\n> parent\n\n- item\n- next\n\nprose\n");

  check(paragraph(quotes, 0).geometry.spaceAfter == 1 && paragraph(quotes, 1).geometry.spaceBefore == 0 &&
          paragraph(quotes, 1).geometry.spaceAfter == 1 && paragraph(quotes, 2).geometry.spaceBefore == 0 &&
          paragraph(quotes, 3).geometry.spaceBefore == 1 && paragraph(quotes, 4).geometry.spaceBefore == 1 &&
          paragraph(quotes, 5).geometry.spaceBefore == 0 && paragraph(quotes, 6).geometry.spaceBefore == 1,
        "Quote transitions separate without starting a new guide on its preceding blank row");

  const auto breaks = parse("> first  \n> next\n>\n> another\n");

  check(paragraph(breaks, 1).geometry.spaceBefore == 0 && paragraph(breaks, 2).geometry.spaceBefore == 1,
        "Quoted hard breaks remain contiguous while separate quote paragraphs get a gap");

  const auto quotedItems = parse("- > first\n- > second\n");

  check(paragraph(quotedItems, 1).geometry.spaceBefore == 0,
        "Quote containers do not force loose spacing between tight list items");
}

void nativeRegressions() {
  const auto multiline = parse("[Foo\n  bar]: /url\n\n[Baz][Foo bar]\n");

  check(multiline.blocks.size() == 1 && text(multiline, 0) == "Baz" &&
          paragraph(multiline, 0).spans.front().link == "/url",
        "CommonMark 541 multiline reference labels normalize before lookup");

  const auto firstDefinition = parse("[foo]: /url1\n\n[foo]: /url2\n\n[bar][foo]\n");

  check(text(firstDefinition, 0) == "bar" && paragraph(firstDefinition, 0).spans.front().link == "/url1",
        "CommonMark 544 keeps the first definition");
  check(text(parse("foo  \n"), 0) == "foo", "CommonMark 645 ignores trailing end-of-block spaces");

  const auto entities = parse("&#87654321; &#x1234567;\n");

  check(text(entities, 0) == "&#87654321; &#x1234567;", "Overlong numeric references remain literal");

  const auto literalUrl = parse("<https://example.org/\\*&amp;>\n");

  check(paragraph(literalUrl, 0).spans.front().link == "https://example.org/\\*&amp;" &&
          text(literalUrl, 0) == "https://example.org/\\*&amp;",
        "Autolink labels and destinations retain literal backslashes and entity-like text");

  const auto attributes = parse("[target](path/&#87654321;/&#x1234567;)\n");

  check(paragraph(attributes, 0).spans.front().link == "path/&#87654321;/&#x1234567;",
        "Attribute numeric reference syntax has the same length limits");

  const auto fencedDefinitions = parse("~~~md\n[raw]: /untouched\n~~~\n\n[raw]\n");

  check(text(fencedDefinitions, 0) == "[raw]: /untouched\n" && text(fencedDefinitions, 1) == "[raw]",
        "Reference-looking lines inside fences remain literal code");

  const auto paragraphDefinition = parse("prose\n[ref]: /url\n\n[ref]\n");

  check(text(paragraphDefinition, 0) == "prose [ref]: /url" && text(paragraphDefinition, 1) == "[ref]",
        "A definition cannot interrupt an already open paragraph");

  const auto notes = parse("A[^n]\n\n[^n]: first\n\n    second\n");

  check(notes.blocks.size() == 3 && text(notes, 1) == "[1] first" && text(notes, 2) == "second [back 1]",
        "Multi-paragraph footnotes keep one prefix and final backlinks");

  std::string source;

  for (unsigned index = 0; index < 40; ++index) {
    source += "> ";
  }

  source += "deep text";

  const auto nested = parse(source);

  check(paragraph(nested, 0).quoteDepth == 40 && paragraph(nested, 0).sourceByteOffset == source.find("deep"),
        "Supported nested quotes retain their own source offset");
}

void containerCompatibility() {
  const auto internalTabs = parse("    a\ta\n");

  check(text(internalTabs, 0) == "a\ta\n", "Internal code tabs remain authored bytes");

  const auto quoteTabs = parse(">\t\tfoo\n");

  check(text(quoteTabs, 0) == "  foo\n" && paragraph(quoteTabs, 0).quoteDepth == 1,
        "Partial tabs after quote markers preserve remaining code indentation");

  const auto listTabs = parse("- foo\n\n\t\tbar\n");

  check(text(listTabs, 1) == "  bar\n" && paragraph(listTabs, 1).listIndent == 2,
        "Partial tabs after list indentation preserve remaining code indentation");

  const auto varying = parse("- a\n - b\n  - c\n   - d\n  - e\n - f\n- g\n");

  check(varying.blocks.size() == 7, "Varying sibling indentation does not create nested lists");

  for (std::size_t index = 0; index < varying.blocks.size(); ++index) {
    check(paragraph(varying, index).listIndent == 2 && paragraph(varying, index).geometry.spaceBefore == 0,
          "Tight sibling lists retain their marker geometry");
  }

  const auto delimiter = parse("1. foo\n2. bar\n3) baz\n");

  check(delimiter.blocks.size() == 3 && text(delimiter, 2) == "baz" && paragraph(delimiter, 2).listMarker == "3. ",
        "Changing an ordered delimiter starts a new list rather than a lazy continuation");

  const auto quoteFence = parse("> ~~~\nfoo\n~~~\n");

  check(quoteFence.blocks.size() == 3 && text(quoteFence, 0).empty() && text(quoteFence, 1) == "foo" &&
          paragraph(quoteFence, 0).quoteDepth == 1 && paragraph(quoteFence, 1).quoteDepth == 0,
        "Unmarked text cannot become lazy content of a quoted code fence");

  const auto quoteSetext = parse("> foo\nbar\n===\n");

  check(quoteSetext.blocks.size() == 1 && text(quoteSetext, 0) == "foo bar ===" &&
          paragraph(quoteSetext, 0).heading == 0,
        "A lazy quote continuation cannot introduce a setext heading");

  const auto thematic = parse("* Foo\n* * *\n* Bar\n");

  check(thematic.blocks.size() == 3 && text(thematic, 1) == "---" && paragraph(thematic, 1).listMarker.empty(),
        "A thematic break takes precedence over a list marker");

  const auto empty = parse("* a\n*\n\n* c\n");

  check(empty.blocks.size() == 3 && text(empty, 1).empty() && text(empty, 2) == "c" &&
          paragraph(empty, 2).geometry.spaceBefore == 1,
        "Empty items preserve the containing loose list across blank lines");

  const auto fenceParagraph = parse("1. ~~~\n   foo\n   ~~~\n\n   bar\n");

  check(fenceParagraph.blocks.size() == 2 && paragraph(fenceParagraph, 1).listIndent == 3 &&
          paragraph(fenceParagraph, 1).geometry.spaceBefore == 1,
        "A paragraph after a fenced block makes that item loose");

  const auto references = parse("[foo]\n\n> [foo]: /first\n\n[foo]: /second\n");

  check(text(references, 0) == "foo" && paragraph(references, 0).spans.front().link == "/first",
        "References are global and their first source definition wins across containers");

  const std::string hardSource = "first  \nsecond";
  const auto hard = parse(hardSource);

  check(paragraph(hard, 0).sourceByteOffset == 0 && paragraph(hard, 1).sourceByteOffset == hardSource.find("second"),
        "Hard-break paragraphs retain distinct original source offsets");

  const std::string imageSource = "before ![x](x.png) after";
  const auto image = parse(imageSource);

  check(paragraph(image, 2).sourceByteOffset == imageSource.find(" after"),
        "The paragraph after an inline image resumes at its original source slice");

  check(paragraph(image, 2).geometry.spaceBefore == 0,
        "An inline image does not insert a paragraph separator before the continuation");
  const std::string tableSource = "| a | b |\n|---|---|\n| ![cover](art.png) | image |\n";
  const auto table = parse(tableSource);
  check(paragraph(table, 1).sourceByteOffset == tableSource.find("cover"),
        "Table image alternatives retain their original byte position");
  const auto code = parse("        foo\n    bar\n");
  check(paragraph(code, 0).sourceByteOffset == 8 && text(code, 0) == "    foo\nbar\n",
        "Code keeps authored indentation while its source location points at the first text");

  std::string zeroSource = "~~~\na";

  zeroSource.push_back('\0');
  zeroSource += "b\n~~~\n";
  check(text(parse(zeroSource), 0) == "a\xef\xbf\xbd"
                                      "b\n",
        "NUL in code becomes one replacement scalar");
}

void manyBlankLines() {
  constexpr std::size_t BLANK_LINE_COUNT = 500000;
  std::string source(BLANK_LINE_COUNT, '\n');

  source += "last\n";
  const auto document = parse(source);

  check(document.blocks.size() == 1 && text(document, 0) == "last" &&
          paragraph(document, 0).sourceByteOffset == BLANK_LINE_COUNT,
        "Blank lines do not multiply full input line tables or consume the logical block limit");
}

void bounds() {
  Limits limits;

  limits.maxExpandedBytes = 1024 * 1024;
  const auto indented = parse(std::string(4096, '\t') + "body", limits);

  check(text(indented, 0).ends_with("body\n") && paragraph(indented, 0).sourceByteOffset == 4096,
        "Expanded indentation keeps byte offsets after a long tab prefix");
  rejects([&] {
    parse(std::string(70000, '\t') + "body", limits);
  });
  limits = {};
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
    const std::string source = "# Heading\n\n> A &amp; B\n\n- item\n";
    const auto mapped = parse(source);
    check(std::get<Paragraph>(mapped.blocks[0]).sourceByteOffset == source.find("Heading"), "Heading source offset");
    check(std::get<Paragraph>(mapped.blocks[1]).sourceByteOffset == source.find("A &"),
          "Quote source offset before entity decode");
    check(std::get<Paragraph>(mapped.blocks[2]).sourceByteOffset == source.find("item"),
          "List source offset excludes marker");
    structure();
    codeBlocks();
    entitiesAndLiteralHtml();
    headingsAndLinks();
    imagesAndOwnership();
    footnotes();
    footnoteContinuation();
    tableAdmission();
    tablesAndBreaks();
    tableSpacing();
    tableAndImageBoundaries();
    containersAndTableCells();
    containerOrderAndListSpacing();
    headingAndContainerRhythm();
    nativeRegressions();
    containerCompatibility();
    manyBlankLines();
    bounds();
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }

  return 0;
}
