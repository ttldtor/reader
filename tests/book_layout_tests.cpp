// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "reader/book_layout.hpp"
#include <cmath>
#include <iostream>
#include <source_location>
#include <stdexcept>

namespace {
using namespace reader;

void check(bool condition, std::source_location location = std::source_location::current()) {
  if (!condition) {
    throw std::runtime_error("Book layout check failed at line " + std::to_string(location.line()));
  }
}

Paragraph paragraph() {
  Paragraph result;
  result.spans.push_back({"An original paragraph with a deliberate final short line."});

  return result;
}

void defaultsAndOwnership() {
  Document document;
  document.format = BookFormat::FB2;
  document.language = "ru-RU";
  document.blocks = {paragraph(), paragraph()};
  const BookStylePreferences preferences;
  const auto original = std::get<Paragraph>(document.blocks[1]).spans.front().text;
  auto at = [&](int columns) {
    return bookParagraphPresentation(document, 1, columns, Alignment::JUSTIFY, &preferences);
  };

  check(at(80).geometry.firstLineIndent == 3.0 / 80);
  check(at(32).geometry.firstLineIndent == 2.0 / 32);
  check(at(8).geometry.firstLineIndent == 0);
  check(at(32).geometry.spaceBefore == 1);
  check(at(32).alignment == Alignment::JUSTIFY);
  check(at(32).hyphenation == HyphenationMode::RUSSIAN);
  check(std::get<Paragraph>(document.blocks[1]).spans.front().text == original);
  check(document.blocks.size() == 2);
  std::vector<BookParagraphTraits> traits;

  for (const auto &block : document.blocks) {
    traits.push_back(bookParagraphTraits(block));
  }

  const auto cached = bookParagraphPresentation(document, 1, 32, Alignment::JUSTIFY, &preferences, traits);
  check(cached.geometry == at(32).geometry);
  check(cached.alignment == at(32).alignment);
  check(cached.hyphenation == at(32).hyphenation);

  check(bookParagraphPresentation(document, 1, 32, Alignment::RIGHT).geometry == ParagraphGeometry{});
  check(bookParagraphPresentation(document, 999, 32, Alignment::LEFT, &preferences).geometry == ParagraphGeometry{});
}

void authorWins() {
  Document document;
  document.format = BookFormat::EPUB;
  auto authored = paragraph();
  authored.role = ParagraphRole::PROSE;
  authored.authoredGeometry.firstLineIndent = true;
  authored.authoredGeometry.spaceBefore = true;
  authored.alignment = Alignment::LEFT;
  document.blocks = {authored, authored};
  BookStylePreferences preferences;
  auto effective = bookParagraphPresentation(document, 1, 32, Alignment::JUSTIFY, &preferences);

  check(effective.geometry == ParagraphGeometry{});
  check(effective.alignment == Alignment::LEFT);
  auto &second = std::get<Paragraph>(document.blocks[1]);
  second.geometry.firstLineIndent = -0.2;
  second.geometry.spaceBefore = 2;
  effective = bookParagraphPresentation(document, 1, 32, Alignment::JUSTIFY, &preferences);
  check(effective.geometry == second.geometry);
  preferences.enabled = false;
  check(bookParagraphPresentation(document, 1, 32, Alignment::JUSTIFY, &preferences).geometry == second.geometry);
}

void exclusionsAndLanguages() {
  Document document;
  document.format = BookFormat::FB2;
  document.language = "en-US";
  document.blocks = {paragraph(), paragraph()};
  BookStylePreferences preferences;
  auto &second = std::get<Paragraph>(document.blocks[1]);
  const auto effective = [&] {
    return bookParagraphPresentation(document, 1, 32, Alignment::JUSTIFY, &preferences);
  };

  check(effective().hyphenation == HyphenationMode::ENGLISH);
  second.language = "fr";
  check(effective().hyphenation == HyphenationMode::OFF);
  preferences.hyphenation = HyphenationMode::RUSSIAN;
  check(effective().hyphenation == HyphenationMode::RUSSIAN);
  second.spans.front().code = true;
  check(effective().hyphenation == HyphenationMode::OFF);
  second.spans.front().code = false;
  second.role = ParagraphRole::VERSE;
  check(effective().geometry == ParagraphGeometry{});
  check(effective().alignment == Alignment::LEFT);
  check(effective().hyphenation == HyphenationMode::OFF);
  second.role = ParagraphRole::CAPTION;
  check(effective().geometry == ParagraphGeometry{});
  second.role = ParagraphRole::AUTO;
  second.listIndent = 2;
  check(effective().geometry == ParagraphGeometry{});
  second.listIndent = 0;
  second.quoteDepth = 1;
  check(effective().geometry == ParagraphGeometry{});
  second.quoteDepth = 0;
  second.tableGroup = 1;
  check(effective().geometry == ParagraphGeometry{});
  second.tableGroup = 0;
  second.preformatted = true;
  check(effective().geometry == ParagraphGeometry{});
  second.preformatted = false;
  document.format = BookFormat::HTML;
  check(effective().geometry == ParagraphGeometry{});
  second.role = ParagraphRole::PROSE;
  check(effective().geometry.firstLineIndent > 0);
  document.format = BookFormat::TEXT;
  document.textLayout = TextLayoutInfo{TextMode::LITERAL};
  check(effective().geometry == ParagraphGeometry{});
  document.textLayout->mode = TextMode::REFLOW;
  check(effective().geometry.firstLineIndent > 0);
  document.format = BookFormat::PDF;
  check(effective().geometry == ParagraphGeometry{});
}

void spacingDoesNotAccumulate() {
  Document document;
  document.format = BookFormat::FB2;
  auto title = paragraph();
  title.heading = 1;
  document.blocks = {paragraph(), title, paragraph(), Paragraph{}, paragraph()};
  const BookStylePreferences preferences;
  auto at = [&](std::size_t block) {
    return bookParagraphPresentation(document, block, 32, Alignment::JUSTIFY, &preferences);
  };

  check(at(1).geometry.spaceBefore == 1);
  check(at(1).geometry.spaceAfter == 1);
  check(at(2).geometry.spaceBefore == 0);
  check(at(3).geometry == ParagraphGeometry{});
  check(at(4).geometry.spaceBefore == 0);
  document.format = BookFormat::MARKDOWN;
  check(at(1).geometry.spaceAfter == 0);
  document.blocks = {paragraph(), paragraph()};
  check(at(1).geometry.spaceBefore == 0);
}
} // namespace

int main() {
  try {
    defaultsAndOwnership();
    authorWins();
    exclusionsAndLanguages();
    spacingDoesNotAccumulate();
    std::cout << "Book layout policy checks passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
