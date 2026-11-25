// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/layout.hpp"

#include <iostream>
#include <limits>
#include <source_location>
#include <stdexcept>

using namespace reader;

namespace {
void check(bool condition, std::source_location location = std::source_location::current()) {
  if (!condition) {
    throw std::runtime_error("Layout check failed at line " + std::to_string(location.line()));
  }
}

std::string text(const TextRow &row) {
  std::string result;

  for (const auto &span : row.spans) {
    result += span.text;
  }

  return result;
}

Layout layout(Paragraph paragraph, int columns, Alignment alignment = Alignment::LEFT) {
  Document doc;
  doc.blocks.emplace_back(std::move(paragraph));
  LayoutOptions options;
  options.columns = columns;
  options.alignment = alignment;

  return buildLayout(doc, options, {});
}

void textLayout() {
  Paragraph p;
  p.spans = {{"one ", true}, {"two three", false, true}};

  auto l = layout(p, 7);

  check(l.rows.size() == 2);
  check(text(std::get<TextRow>(l.rows[0])) == "one two");
  check(std::get<TextRow>(l.rows[0]).spans.size() == 2);
  check(text(std::get<TextRow>(l.rows[1])) == "three");

  auto center = layout(p, 10, Alignment::CENTER);

  check(std::get<TextRow>(center.rows[0]).leading == 1);

  auto right = layout(p, 10, Alignment::RIGHT);

  check(std::get<TextRow>(right.rows[0]).leading == 3);

  auto justified = layout(p, 9, Alignment::JUSTIFY);

  check(text(std::get<TextRow>(justified.rows[0])) == "one   two");
  check(text(std::get<TextRow>(justified.rows[1])) == "three");

  Paragraph links;
  links.spans = {{"one ", false, false, false, "first"}, {"two three", false, false, false, "second"}};

  auto linked = layout(links, 7);
  const auto &linkedFirst = std::get<TextRow>(linked.rows[0]);
  const auto &linkedSecond = std::get<TextRow>(linked.rows[1]);

  check(linkedFirst.spans.size() == 2);
  check(linkedFirst.spans[0].link == "first");
  check(linkedFirst.spans[1].link == "second");
  check(linkedSecond.spans.size() == 1 && linkedSecond.spans[0].link == "second");
  Paragraph heading{{{"hi"}}, {}, 1};
  check(std::get<TextRow>(layout(heading, 8).rows[0]).leading == 3);
  heading.alignment = Alignment::RIGHT;
  check(std::get<TextRow>(layout(heading, 8).rows[0]).leading == 6);
  check(layout(Paragraph{}, 1).rows.size() == 1);

  Paragraph unicode{{{"Привет 世界 e\xCC\x81 👩‍💻"}}};

  auto u = layout(unicode, 4);

  for (const auto &row : u.rows) {
    auto measured = portals::GraphemeText::from(text(std::get<TextRow>(row)));

    check(measured && measured->measure() <= 4);
  }
  Paragraph mixed{{{"e"}, {"\xCC\x81", true}, {" xyz", false, true}}};

  auto m = layout(mixed, 2);

  check(text(std::get<TextRow>(m.rows[0])) == "e\xCC\x81");
  check(std::get<TextRow>(m.rows[0]).spans.size() == 1);

  auto narrow = layout(Paragraph{{{"abcdef"}}}, 2);

  check(narrow.rows.size() == 3);
}

void paragraphGeometry() {
  Paragraph paragraph{{{"one two three four five six"}}};
  paragraph.geometry = {
    .leftInset = 0.2, .rightInset = 0.1, .firstLineIndent = 0.2, .spaceBefore = 0.5, .spaceAfter = 1.0};

  const auto prepared = layout(paragraph, 20);

  check(prepared.rows.size() == 5);
  check(text(std::get<TextRow>(prepared.rows.front())).empty());
  check(std::get<TextRow>(prepared.rows[1]).leading == 8);
  check(text(std::get<TextRow>(prepared.rows[1])) == "one two");
  check(std::get<TextRow>(prepared.rows[2]).leading == 4);
  check(text(std::get<TextRow>(prepared.rows[2])) == "three four");
  check(prepared.rowForTextRange(0, 8, 13) == 2);
  check(renderedMatchRanges(std::get<TextRow>(prepared.rows[2]), 8, 13) == std::vector<TextByteRange>{{0, 5}});
  check(paragraphLayoutText(paragraph) == "one two three four five six");
  check(prepared.restore(prepared.anchor(2)) == 2);

  paragraph.geometry.spaceBefore = paragraph.geometry.spaceAfter = 0;
  paragraph.geometry.firstLineIndent = -0.1;

  const auto hanging = layout(paragraph, 20);

  check(std::get<TextRow>(hanging.rows.front()).leading == 2);
  check(std::get<TextRow>(hanging.rows[1]).leading == 4);

  paragraph.spans = {{"hi"}};
  paragraph.geometry = {.leftInset = 0.2, .rightInset = 0.1};

  check(std::get<TextRow>(layout(paragraph, 20, Alignment::CENTER).rows[0]).leading == 10);
  check(std::get<TextRow>(layout(paragraph, 20, Alignment::RIGHT).rows[0]).leading == 16);

  paragraph.spans = {{"世界 e\xCC\x81"}};
  paragraph.geometry = {.leftInset = 1.0, .rightInset = 1.0, .firstLineIndent = 1.0};

  for (int columns : {2, 3, 5, 10}) {
    const auto narrow = layout(paragraph, columns);

    for (const auto &value : narrow.rows) {
      const auto &row = std::get<TextRow>(value);
      const auto measured = portals::GraphemeText::from(text(row));

      check(measured && row.leading >= 0 && measured->measure() + row.leading <= columns);
    }
  }

  paragraph.preformatted = true;
  paragraph.spans = {{"ab\n\tx"}};
  paragraph.geometry = {.leftInset = 0.2, .rightInset = 0.1, .firstLineIndent = 0.1};

  const auto literal = layout(paragraph, 10);

  check(std::get<TextRow>(literal.rows[0]).leading == 3);
  check(std::get<TextRow>(literal.rows[1]).leading == 2);
  check(text(std::get<TextRow>(literal.rows[1])) == "    x");

  Document document;
  paragraph.geometry = {.spaceBefore = 1000000, .spaceAfter = 1000000};
  paragraph.preformatted = false;
  paragraph.spans = {{"a"}};
  document.blocks.emplace_back(paragraph);
  LayoutOptions options;
  options.columns = 1;
  options.maxParagraphSpacingRows = 1;

  check(buildLayout(document, options, {}).rows.size() == 3);
  options.maxParagraphSpacingRows = 0;
  check(buildLayout(document, options, {}).rows.size() == 1);
  options.maxParagraphSpacingRows = 1;
  options.maxRows = 2;

  try {
    buildLayout(document, options, {});
    check(false);
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::LIMIT_EXCEEDED);
  }

  paragraph.geometry = {.firstLineIndent = std::numeric_limits<double>::infinity()};

  try {
    layout(paragraph, 10);
    check(false);
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::INVALID_DOCUMENT);
  }
}

void preformattedLayout() {
  Paragraph paragraph;
  paragraph.preformatted = true;
  paragraph.alignment = Alignment::JUSTIFY;
  paragraph.spans = {{"  x\n\ty\n\n  世界e", false, false, false, "target", true},
                     {"\xCC\x81!", true, false, false, "other", true}};

  paragraph.spans[0].authoredToken = CodeToken::TYPE;
  paragraph.spans[0].token = CodeToken::KEYWORD;
  paragraph.spans[1].authoredToken = CodeToken::STRING;
  paragraph.spans[1].token = CodeToken::STRING;

  const auto prepared = layout(paragraph, 6, Alignment::CENTER);
  const std::vector<std::string> expected{"  x", "    y", "", "  世界", "e\xCC\x81!"};

  check(prepared.rows.size() == expected.size());

  for (std::size_t index = 0; index < expected.size(); ++index) {
    const auto &row = std::get<TextRow>(prepared.rows[index]);

    check(row.preformatted && row.leading == 0);
    check(text(row) == expected[index]);

    for (const auto &span : row.spans)
      check(span.code);
  }

  const auto &last = std::get<TextRow>(prepared.rows.back());

  check(last.spans.size() == 2 && last.spans[0].link == "target" && last.spans[1].link == "other");
  check(last.spans[0].token == CodeToken::KEYWORD && last.spans[0].authoredToken == CodeToken::TYPE &&
        last.spans[1].token == CodeToken::STRING && last.spans[1].authoredToken == CodeToken::STRING);

  Paragraph boundaries;
  boundaries.preformatted = true;
  boundaries.spans = {{"abcd\n\n\tx\n"}};

  const auto wrapped = layout(boundaries, 2);
  const std::vector<std::string> boundaryRows{"ab", "cd", "", "  ", "  ", "x", ""};

  check(wrapped.rows.size() == boundaryRows.size());

  for (std::size_t index = 0; index < boundaryRows.size(); ++index)
    check(text(std::get<TextRow>(wrapped.rows[index])) == boundaryRows[index]);

  check(std::get<TextRow>(layout(Paragraph{{}, {}, 0, true}, 2).rows.front()).preformatted);

  Paragraph inlineCode{{{"a", false, false, false, {}, true}, {"b"}}};

  const auto inlineLayout = layout(inlineCode, 3);
  const auto &inlineRow = std::get<TextRow>(inlineLayout.rows.front());

  check(!inlineRow.preformatted && inlineRow.spans.size() == 2);
  check(inlineRow.spans[0].code && !inlineRow.spans[1].code);

  Paragraph tabAfterWrap{{{"abcdef\tz"}}, {}, 0, true};

  const auto tabLayout = layout(tabAfterWrap, 3);

  check(tabLayout.rows.size() == 3);
  check(text(std::get<TextRow>(tabLayout.rows[2])) == "  z");

  Paragraph unsafe{{{"a\x1b\tb\n\xC2\x85z"}}, {}, 0, true};

  const auto sanitized = layout(unsafe, 8);

  check(sanitized.rows.size() == 2);
  check(text(std::get<TextRow>(sanitized.rows[0])) == "a   b");
  check(text(std::get<TextRow>(sanitized.rows[1])) == " z");

  for (const auto &row : sanitized.rows) {
    for (unsigned char byte : text(std::get<TextRow>(row)))
      check(byte >= 0x20 && byte != 0x7f);
  }

  for (const auto &invalid : {Paragraph{{{"\xFF"}}, {}, 0, true}, Paragraph{{{"世"}}, {}, 0, true}}) {
    try {
      (void)layout(invalid, 1);
      check(false);
    } catch (const ReaderError &error) {
      check(error.code == ErrorCode::INVALID_DOCUMENT);
    }
  }

  Document limited;
  limited.blocks.emplace_back(paragraph);
  LayoutOptions options;
  options.columns = 6;
  options.maxRows = expected.size() - 1;

  try {
    (void)buildLayout(limited, options, {});
    check(false);
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::LIMIT_EXCEEDED);
  }
}

void canonicalParagraphText() {
  Paragraph paragraph{{{"a\n\t\x1b"}, {"\xC2\x85z\r", true}}};

  check(paragraphLayoutText(paragraph) == "a    z ");
  paragraph.preformatted = true;
  check(paragraphLayoutText(paragraph) == "a\n\t  z ");
  check(paragraphLayoutText(Paragraph{}).empty());

  // Each span is sanitized independently, matching the layout contract.
  Paragraph splitCodePoint{{{"\xC3"}, {"\xA9"}}};

  try {
    (void)paragraphLayoutText(splitCodePoint);
    check(false);
  } catch (const ReaderError &error) {
    check(error.code == ErrorCode::INVALID_DOCUMENT);
  }

  const auto prepared = layout(Paragraph{{{"a\xC2\x85"}, {"b", true}}}, 3);
  const auto &row = std::get<TextRow>(prepared.rows.front());

  check(text(row) == "a b");
  check(renderedMatchRanges(row, 2, 3) == std::vector<TextByteRange>{{2, 3}});
}

void sourceRangesAndReflow() {
  Paragraph paragraph{{{"one ", true}, {"two three", false, true}}};

  const auto prepared = layout(paragraph, 7);
  const auto &first = std::get<TextRow>(prepared.rows[0]);
  const auto &second = std::get<TextRow>(prepared.rows[1]);

  check((first.source == TextByteRange{0, 8}));
  check((second.source == TextByteRange{8, 13}));
  check(first.sourceRuns.size() == 1 && second.sourceRuns.size() == 1);
  check(renderedMatchRanges(first, 4, 7) == std::vector<TextByteRange>{{4, 7}});
  check(renderedMatchRanges(first, 6, 10) == std::vector<TextByteRange>{{6, 7}});
  check(renderedMatchRanges(second, 6, 10) == std::vector<TextByteRange>{{0, 2}});
  check(renderedMatchRanges(first, 7, 8).empty());
  check(prepared.rowForTextRange(0, 8, 13) == 1);
  check(prepared.rowForTextRange(0, 7, 8) == 0);
  check(prepared.rowForTextRange(0, 7, 10) == 1);
  check(prepared.rowForTextRange(0, 8, 8) == 1);
  check(prepared.rowForTextRange(0, std::numeric_limits<std::size_t>::max(), std::numeric_limits<std::size_t>::max()) ==
        1);

  const auto reflowed = layout(paragraph, 5);

  check(reflowed.rowForTextRange(0, 4, 7) == 1);
  check(renderedMatchRanges(std::get<TextRow>(reflowed.rows[1]), 4, 7) == std::vector<TextByteRange>{{0, 3}});

  const auto justified = layout(paragraph, 9, Alignment::JUSTIFY);
  const auto &expanded = std::get<TextRow>(justified.rows.front());

  check(text(expanded) == "one   two");
  check(expanded.sourceRuns.size() <= 3);
  check(renderedMatchRanges(expanded, 3, 4) == std::vector<TextByteRange>{{3, 6}});
  check(renderedMatchRanges(expanded, 4, 7) == std::vector<TextByteRange>{{6, 9}});
  check(renderedMatchRanges(expanded, 3, 7) == std::vector<TextByteRange>{{3, 9}});
  check(renderedMatchRanges(expanded, 0, 13) == std::vector<TextByteRange>{{0, 9}});

  const auto centered = layout(Paragraph{{{"hi"}}}, 8, Alignment::CENTER);
  const auto &centerRow = std::get<TextRow>(centered.rows.front());

  check(centerRow.leading == 3);
  check(renderedMatchRanges(centerRow, 0, 2) == std::vector<TextByteRange>{{0, 2}});
  check(renderedMatchRanges(centerRow, 2, 2).empty());
  check(renderedMatchRanges(centerRow, 3, 1).empty());

  // Per-byte style boundaries must not turn source mappings into per-byte storage.
  Paragraph fragmented;

  for (std::size_t index = 0; index < 512; ++index) {
    fragmented.spans.push_back({"x", index % 2 == 0});
  }

  const auto compact = layout(fragmented, 512);
  const auto &compactRow = std::get<TextRow>(compact.rows.front());

  check(compactRow.spans.size() == 512);
  check(compactRow.sourceRuns.size() == 1);
  check(renderedMatchRanges(compactRow, 200, 400) == std::vector<TextByteRange>{{200, 400}});
}

void unicodeSourceRanges() {
  Paragraph paragraph{{{" e"}, {"\xCC\x81", true}, {"世", false, true}, {"界 z"}}};

  const auto canonical = paragraphLayoutText(paragraph);
  const auto prepared = layout(paragraph, 4);
  const auto &first = std::get<TextRow>(prepared.rows[0]);
  const auto &second = std::get<TextRow>(prepared.rows[1]);

  check(canonical == " e\xCC\x81世界 z");
  check(text(first) == "e\xCC\x81世");
  check(text(second) == "界 z");
  check(first.spans.size() == 2 && !first.spans[0].bold && first.spans[1].italic);
  check(first.sourceRuns.size() == 1 && second.sourceRuns.size() == 1);
  check(renderedMatchRanges(first, 2, 3) == std::vector<TextByteRange>{{0, 3}});
  check(renderedMatchRanges(first, 5, 6) == std::vector<TextByteRange>{{3, 6}});
  check(renderedMatchRanges(first, 1, 10) == std::vector<TextByteRange>{{0, 6}});
  check(renderedMatchRanges(second, 1, 10) == std::vector<TextByteRange>{{0, 3}});
  check(prepared.rowForTextRange(0, 8, 9) == 1);

  Paragraph joinedEmoji{{{"👩"}, {"‍", true}, {"💻!", false, true}}};

  const auto emojiLayout = layout(joinedEmoji, 2);
  const auto &emojiRow = std::get<TextRow>(emojiLayout.rows.front());

  check(text(emojiRow) == "👩‍💻");
  check(renderedMatchRanges(emojiRow, 5, 6) == std::vector<TextByteRange>{{0, 11}});
  check(renderedMatchRanges(emojiRow, 11, 12).empty());
  check(emojiLayout.rowForTextRange(0, 11, 12) == 1);
}

void literalSourceRanges() {
  Paragraph paragraph{{{"\tabc\n\nx\tz\n"}}, {}, 0, true};

  const auto prepared = layout(paragraph, 2);
  const std::vector<std::string> expected{"  ", "  ", "ab", "c", "", "x ", "  ", "z", ""};

  check(paragraphLayoutText(paragraph) == "\tabc\n\nx\tz\n");
  check(prepared.rows.size() == expected.size());

  for (std::size_t index = 0; index < expected.size(); ++index) {
    check(text(std::get<TextRow>(prepared.rows[index])) == expected[index]);
  }

  check(renderedMatchRanges(std::get<TextRow>(prepared.rows[0]), 0, 1) == std::vector<TextByteRange>{{0, 2}});
  check(renderedMatchRanges(std::get<TextRow>(prepared.rows[1]), 0, 1) == std::vector<TextByteRange>{{0, 2}});
  check(prepared.rowForTextRange(0, 0, 1) == 0);
  check(renderedMatchRanges(std::get<TextRow>(prepared.rows[3]), 4, 5).empty());
  check(prepared.rowForTextRange(0, 4, 5) == 3);
  check(prepared.rowForTextRange(0, 5, 6) == 4);
  check(renderedMatchRanges(std::get<TextRow>(prepared.rows[5]), 7, 8) == std::vector<TextByteRange>{{1, 2}});
  check(renderedMatchRanges(std::get<TextRow>(prepared.rows[6]), 7, 8) == std::vector<TextByteRange>{{0, 2}});
  check(prepared.rowForTextRange(0, 7, 8) == 5);
  check(prepared.rowForTextRange(0, 9, 10) == 7);
  check(prepared.rowForTextRange(0, 10, 10) == 8);

  const auto wide = layout(Paragraph{{{"x\tz"}}, {}, 0, true}, 8);
  const auto &wideRow = std::get<TextRow>(wide.rows.front());

  check(text(wideRow) == "x   z");
  check(renderedMatchRanges(wideRow, 1, 2) == std::vector<TextByteRange>{{1, 4}});

  // Rendering a TAB as spaces can join a following standalone combining mark.
  // Selection follows the displayed grapheme while source offsets stay canonical.
  const auto combining = layout(Paragraph{{{"\t\xCC\x81x"}}, {}, 0, true}, 8);
  const auto &combiningRow = std::get<TextRow>(combining.rows.front());

  check(renderedMatchRanges(combiningRow, 1, 3) == std::vector<TextByteRange>{{3, 6}});
  check(renderedMatchRanges(combiningRow, 0, 1) == std::vector<TextByteRange>{{0, 6}});
}

void expandedRowSelection() {
  constexpr std::size_t SOURCE_TABS = 256 * 1024 + 1;
  constexpr std::size_t TAB_COLUMNS = 4;
  constexpr auto RENDERED_BYTES = SOURCE_TABS * TAB_COLUMNS;
  Paragraph paragraph{{{std::string(SOURCE_TABS, '\t')}}, {}, 0, true};

  const auto prepared = layout(paragraph, static_cast<int>(RENDERED_BYTES));
  const auto &row = std::get<TextRow>(prepared.rows.front());

  check(prepared.rows.size() == 1);
  check(text(row).size() == RENDERED_BYTES);
  check(renderedMatchRanges(row, SOURCE_TABS - 1, SOURCE_TABS) ==
        std::vector<TextByteRange>{{RENDERED_BYTES - TAB_COLUMNS, RENDERED_BYTES}});
}

void omittedSourceRanges() {
  const auto trimmed = layout(Paragraph{{{"  aa   bb  "}}}, 3);
  const auto &first = std::get<TextRow>(trimmed.rows[0]);
  const auto &second = std::get<TextRow>(trimmed.rows[1]);

  check(text(first) == "aa" && text(second) == "bb");
  check(renderedMatchRanges(first, 0, 2).empty());
  check(renderedMatchRanges(first, 4, 7).empty());
  check(renderedMatchRanges(second, 9, 11).empty());
  check(trimmed.rowForTextRange(0, 0, 2) == 0);
  check(trimmed.rowForTextRange(0, 4, 7) == 0);
  check(trimmed.rowForTextRange(0, 9, 11) == 1);

  const auto blank = layout(Paragraph{{{"    "}}}, 2);

  check(blank.rows.size() == 1);
  check(std::get<TextRow>(blank.rows.front()).sourceRuns.empty());
  check(blank.rowForTextRange(0, 1, 3) == 0);
  check(Layout{}.rowForTextRange(50, 10, 20) == 0);

  Document document;
  document.blocks.emplace_back(ImageBlock{"cover", {}});
  document.blocks.emplace_back(Paragraph{{{"abcd"}}});
  document.blocks.emplace_back(Paragraph{});
  LayoutOptions options;
  options.columns = 2;

  const auto mixed = buildLayout(document, options, [](std::string_view) {
    return PixelSize{1, 1};
  });

  check(mixed.rowForTextRange(0, 0, 1) == 0);
  check(mixed.rowForTextRange(1, 2, 4) == 2);
  check(mixed.rowForTextRange(2, 100, 101) == 3);
  check(mixed.rowForTextRange(std::numeric_limits<std::size_t>::max(), 0, 1) == 3);
}

void imagesAndLimits() {
  Document doc;
  doc.blocks.emplace_back(ImageBlock{"cover", {}});
  LayoutOptions options;
  options.columns = 10;
  options.cell = {10, 20};

  auto l = buildLayout(doc, options, [](std::string_view) {
    return PixelSize{200, 100};
  });

  check(l.rows.size() == 3);

  const auto &first = std::get<ImageRow>(l.rows[0]);
  const auto &last = std::get<ImageRow>(l.rows[2]);

  check((first.size == PixelSize{100, 50}));
  check(first.leading == 0 && last.pixelY == 40);
  options.maxRows = 2;
  try {
    buildLayout(doc, options, [](std::string_view) {
      return PixelSize{1, std::numeric_limits<int>::max()};
    });
    check(false);
  } catch (const ReaderError &e) {
    check(e.code == ErrorCode::LIMIT_EXCEEDED);
  }
  options.columns = 0;
  try {
    buildLayout(doc, options, {});
    check(false);
  } catch (const ReaderError &) {
  }
}

void anchorsAndSanitization() {
  Paragraph p{{{"one two three four five six seven eight"}}};

  auto a = layout(p, 5);
  auto b = layout(p, 8);
  auto anchor = a.anchor(a.rows.size() / 2);
  auto restored = b.anchor(b.restore(anchor));

  check(restored.block == anchor.block);
  check(restored.fraction >= 0.0 && restored.fraction <= 1.0);

  auto clean = sanitizeText("a\x1b[31m\n\xC2\x85z");

  for (unsigned char c : clean) {
    check(c >= 0x20 && c != 0x7f);
  }
  try {
    sanitizeText("\xFF");
    check(false);
  } catch (const ReaderError &e) {
    check(e.code == ErrorCode::INVALID_DOCUMENT);
  }
}
} // namespace

int main() {
  try {
    canonicalParagraphText();
    sourceRangesAndReflow();
    unicodeSourceRanges();
    literalSourceRanges();
    omittedSourceRanges();
    expandedRowSelection();
    paragraphGeometry();
    preformattedLayout();
    textLayout();
    imagesAndLimits();
    anchorsAndSanitization();
    std::cout << "layout tests passed\n";
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
