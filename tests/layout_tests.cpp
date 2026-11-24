#include "reader/layout.hpp"

#include <cassert>
#include <iostream>
#include <limits>

using namespace reader;

namespace {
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
  assert(l.rows.size() == 2);
  assert(text(std::get<TextRow>(l.rows[0])) == "one two");
  assert(std::get<TextRow>(l.rows[0]).spans.size() == 2);
  assert(text(std::get<TextRow>(l.rows[1])) == "three");

  auto center = layout(p, 10, Alignment::CENTER);
  assert(std::get<TextRow>(center.rows[0]).leading == 1);
  auto right = layout(p, 10, Alignment::RIGHT);
  assert(std::get<TextRow>(right.rows[0]).leading == 3);
  auto justified = layout(p, 9, Alignment::JUSTIFY);
  assert(text(std::get<TextRow>(justified.rows[0])) == "one   two");
  assert(text(std::get<TextRow>(justified.rows[1])) == "three");

  Paragraph links;
  links.spans = {{"one ", false, false, false, "first"}, {"two three", false, false, false, "second"}};
  auto linked = layout(links, 7);
  const auto &linkedFirst = std::get<TextRow>(linked.rows[0]);
  const auto &linkedSecond = std::get<TextRow>(linked.rows[1]);
  assert(linkedFirst.spans.size() == 2);
  assert(linkedFirst.spans[0].link == "first");
  assert(linkedFirst.spans[1].link == "second");
  assert(linkedSecond.spans.size() == 1 && linkedSecond.spans[0].link == "second");
  Paragraph heading{{{"hi"}}, {}, 1};
  assert(std::get<TextRow>(layout(heading, 8).rows[0]).leading == 3);
  heading.alignment = Alignment::RIGHT;
  assert(std::get<TextRow>(layout(heading, 8).rows[0]).leading == 6);
  assert(layout(Paragraph{}, 1).rows.size() == 1);

  Paragraph unicode{{{"Привет 世界 e\xCC\x81 👩‍💻"}}};
  auto u = layout(unicode, 4);
  for (const auto &row : u.rows) {
    auto measured = portals::GraphemeText::from(text(std::get<TextRow>(row)));
    assert(measured && measured->measure() <= 4);
  }
  Paragraph mixed{{{"e"}, {"\xCC\x81", true}, {" xyz", false, true}}};
  auto m = layout(mixed, 2);
  assert(text(std::get<TextRow>(m.rows[0])) == "e\xCC\x81");
  assert(std::get<TextRow>(m.rows[0]).spans.size() == 1);
  auto narrow = layout(Paragraph{{{"abcdef"}}}, 2);
  assert(narrow.rows.size() == 3);
}

void imagesAndLimits() {
  Document doc;
  doc.blocks.emplace_back(ImageBlock{"cover", {}});
  LayoutOptions options;
  options.columns = 10;
  options.cell = {10, 20};
  auto l = buildLayout(doc, options, [](std::string_view) { return PixelSize{200, 100}; });
  assert(l.rows.size() == 3);
  const auto &first = std::get<ImageRow>(l.rows[0]);
  const auto &last = std::get<ImageRow>(l.rows[2]);
  assert((first.size == PixelSize{100, 50}));
  assert(first.leading == 0 && last.pixelY == 40);
  options.maxRows = 2;
  try {
    buildLayout(doc, options, [](std::string_view) { return PixelSize{1, std::numeric_limits<int>::max()}; });
    assert(false);
  } catch (const ReaderError &e) {
    assert(e.code == ErrorCode::LIMIT_EXCEEDED);
  }
  options.columns = 0;
  try {
    buildLayout(doc, options, {});
    assert(false);
  } catch (const ReaderError &) {
  }
}

void anchorsAndSanitization() {
  Paragraph p{{{"one two three four five six seven eight"}}};
  auto a = layout(p, 5);
  auto b = layout(p, 8);
  auto anchor = a.anchor(a.rows.size() / 2);
  auto restored = b.anchor(b.restore(anchor));
  assert(restored.block == anchor.block);
  assert(restored.fraction >= 0.0 && restored.fraction <= 1.0);
  auto clean = sanitizeText("a\x1b[31m\n\xC2\x85z");
  for (unsigned char c : clean) {
    assert(c >= 0x20 && c != 0x7f);
  }
  try {
    sanitizeText("\xFF");
    assert(false);
  } catch (const ReaderError &e) {
    assert(e.code == ErrorCode::INVALID_DOCUMENT);
  }
}
} // namespace

int main() {
  textLayout();
  imagesAndLimits();
  anchorsAndSanitization();
  std::cout << "layout tests passed\n";
}
