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

void imagesAndLimits() {
  Document doc;
  doc.blocks.emplace_back(ImageBlock{"cover", {}});
  LayoutOptions options;
  options.columns = 10;
  options.cell = {10, 20};
  auto l = buildLayout(doc, options, [](std::string_view) { return PixelSize{200, 100}; });
  check(l.rows.size() == 3);
  const auto &first = std::get<ImageRow>(l.rows[0]);
  const auto &last = std::get<ImageRow>(l.rows[2]);
  check((first.size == PixelSize{100, 50}));
  check(first.leading == 0 && last.pixelY == 40);
  options.maxRows = 2;
  try {
    buildLayout(doc, options, [](std::string_view) { return PixelSize{1, std::numeric_limits<int>::max()}; });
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
