// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include "book_style.hpp"
#include <span>

namespace reader {
/** @brief Scalar presentation, independent of canonical text and block identities. */
struct BookParagraphPresentation {
  ParagraphGeometry geometry;                        ///< Authored geometry with eligible defaults filled in.
  Alignment alignment;                               ///< Authored alignment or the current per-book choice.
  HyphenationMode hyphenation{HyphenationMode::OFF}; ///< Resolved language; never AUTO.
};

/** @brief Cached facts about one canonical block, independent of presentation. */
struct BookParagraphTraits {
  bool hasText{};       ///< The paragraph contains at least one nonempty text span.
  bool protectedRuns{}; ///< The paragraph contains inline code or a link.
};

/** @brief Inspect one canonical block once to cache its typography facts.
 * @param block Immutable paragraph or non-paragraph block.
 * @return Facts for this block; non-paragraph blocks return empty facts.
 */
[[nodiscard]] BookParagraphTraits bookParagraphTraits(const Block &block) noexcept;

/** @brief Resolve typography without copying spans or changing canonical text.
 * @param document Immutable source with natural-language metadata.
 * @param block Canonical paragraph index.
 * @param columns Actual width of one reading column.
 * @param alignment Current per-book choice, independent of the default for new books.
 * @param preferences Optional profile; null preserves source geometry.
 * @param traits Optional facts indexed by canonical block; missing entries are inspected on demand.
 * @return Scalar presentation; non-paragraph blocks return empty geometry. With cached facts,
 * current and neighboring lookups are constant time; no source bytes are changed.
 */
BookParagraphPresentation bookParagraphPresentation(const Document &document, std::size_t block, int columns,
                                                    Alignment alignment,
                                                    const BookStylePreferences *preferences = nullptr,
                                                    std::span<const BookParagraphTraits> traits = {}) noexcept;
} // namespace reader
