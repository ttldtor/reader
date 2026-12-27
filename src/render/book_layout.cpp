// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "reader/book_layout.hpp"
#include <algorithm>
#include <string_view>

namespace reader {
namespace {
bool markup(BookFormat format) noexcept {
  return format == BookFormat::HTML || format == BookFormat::XHTML || format == BookFormat::EPUB ||
         format == BookFormat::MOBI || format == BookFormat::CHM;
}

bool reflowable(const Document &document) noexcept {
  switch (document.format) {
  case BookFormat::FB2:
  case BookFormat::FB2_ZIP:
  case BookFormat::EPUB:
  case BookFormat::MOBI:
  case BookFormat::MARKDOWN:
  case BookFormat::HTML:
  case BookFormat::XHTML:
  case BookFormat::DOCX:
  case BookFormat::ODT:
  case BookFormat::RTF:
  case BookFormat::DOC:
  case BookFormat::CHM:
    return true;
  case BookFormat::TEXT:
    return document.textLayout && document.textLayout->mode == TextMode::REFLOW;
  default:
    return false;
  }
}

bool prose(const Paragraph &paragraph, BookFormat format, bool hasText) noexcept {
  return !paragraph.heading && !paragraph.preformatted && !paragraph.codeGroup && paragraph.syntaxLanguage.empty() &&
         !paragraph.quoteDepth && !paragraph.listIndent && paragraph.listMarker.empty() && !paragraph.tableGroup &&
         paragraph.tableCells.empty() &&
         (paragraph.role == ParagraphRole::PROSE || (paragraph.role == ParagraphRole::AUTO && !markup(format))) &&
         paragraph.alignment != Alignment::CENTER && paragraph.alignment != Alignment::RIGHT && hasText;
}

bool heading(const Paragraph &paragraph, bool hasText) noexcept {
  return paragraph.heading && !paragraph.preformatted && !paragraph.codeGroup && !paragraph.quoteDepth &&
         !paragraph.listIndent && paragraph.listMarker.empty() && !paragraph.tableGroup &&
         paragraph.tableCells.empty() && hasText;
}

HyphenationMode languageMode(std::string_view language) noexcept {
  const auto primary = language.substr(0, language.find_first_of("-_"));

  if (primary.size() == 2 && (primary[0] == 'e' || primary[0] == 'E') && (primary[1] == 'n' || primary[1] == 'N')) {
    return HyphenationMode::ENGLISH;
  }

  if (primary.size() == 2 && (primary[0] == 'r' || primary[0] == 'R') && (primary[1] == 'u' || primary[1] == 'U')) {
    return HyphenationMode::RUSSIAN;
  }

  return HyphenationMode::OFF;
}
} // namespace

BookParagraphTraits bookParagraphTraits(const Block &block) noexcept {
  BookParagraphTraits result;
  if (const auto *paragraph = std::get_if<Paragraph>(&block)) {
    for (const auto &span : paragraph->spans) {
      result.hasText = result.hasText || !span.text.empty();
      result.protectedRuns = result.protectedRuns || span.code || !span.link.empty();
      if (result.hasText && result.protectedRuns) {
        break;
      }
    }
  }
  return result;
}

BookParagraphPresentation bookParagraphPresentation(const Document &document, std::size_t block, int columns,
                                                    Alignment alignment, const BookStylePreferences *preferences,
                                                    std::span<const BookParagraphTraits> traits) noexcept {
  if (block >= document.blocks.size()) {
    return {{}, alignment};
  }

  const auto *paragraph = std::get_if<Paragraph>(&document.blocks[block]);

  if (!paragraph) {
    return {{}, alignment};
  }

  BookParagraphPresentation result{
    paragraph->geometry, paragraph->preformatted
                           ? Alignment::LEFT
                           : paragraph->alignment.value_or(paragraph->heading                        ? Alignment::CENTER
                                                           : paragraph->role == ParagraphRole::VERSE ? Alignment::LEFT
                                                                                                     : alignment)};

  if (!preferences || !preferences->enabled || !reflowable(document) || columns <= 0) {
    return result;
  }

  const auto *previous = block ? std::get_if<Paragraph>(&document.blocks[block - 1]) : nullptr;
  const auto *next = block + 1 < document.blocks.size() ? std::get_if<Paragraph>(&document.blocks[block + 1]) : nullptr;
  const bool markdownSpacing = document.format == BookFormat::MARKDOWN;
  const auto facts = [&](std::size_t index) {
    return index < traits.size() ? traits[index] : bookParagraphTraits(document.blocks[index]);
  };
  const auto currentTraits = facts(block);

  if (heading(*paragraph, currentTraits.hasText) && !markdownSpacing) {
    if (previous && facts(block - 1).hasText && !paragraph->authoredGeometry.spaceBefore &&
        result.geometry.spaceBefore == 0 && !previous->authoredGeometry.spaceAfter &&
        previous->geometry.spaceAfter == 0) {
      result.geometry.spaceBefore = std::min(preferences->headingGapRows, 3u);
    }

    if (next && facts(block + 1).hasText && !paragraph->authoredGeometry.spaceAfter &&
        result.geometry.spaceAfter == 0 && !next->authoredGeometry.spaceBefore && next->geometry.spaceBefore == 0) {
      result.geometry.spaceAfter = std::min(preferences->headingGapRows, 3u);
    }
  }

  if (!prose(*paragraph, document.format, currentTraits.hasText)) {
    return result;
  }

  // A narrow column should retain most of its width even with a large user indent.
  constexpr int MIN_COLUMNS_PER_INDENT_CELL = 12;
  const auto indent =
    std::min({preferences->firstLineCells, 8u, static_cast<unsigned>(columns / MIN_COLUMNS_PER_INDENT_CELL)});

  if (!paragraph->authoredGeometry.firstLineIndent && result.geometry.firstLineIndent == 0) {
    result.geometry.firstLineIndent = static_cast<double>(indent) / columns;
  }

  if (!markdownSpacing && previous && prose(*previous, document.format, facts(block - 1).hasText) &&
      !paragraph->authoredGeometry.spaceBefore && result.geometry.spaceBefore == 0 &&
      !previous->authoredGeometry.spaceAfter && previous->geometry.spaceAfter == 0) {
    result.geometry.spaceBefore = std::min(preferences->paragraphGapRows, 2u);
  }

  // Inline code and link addresses must not acquire display hyphens.
  if (!currentTraits.protectedRuns) {
    result.hyphenation = preferences->hyphenation == HyphenationMode::AUTO
                           ? languageMode(paragraph->language.empty() ? std::string_view(document.language)
                                                                      : std::string_view(paragraph->language))
                           : preferences->hyphenation;
  }

  return result;
}
} // namespace reader
