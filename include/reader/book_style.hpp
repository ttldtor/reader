// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include "document.hpp"
#include <cstdint>

namespace reader {
/** @brief Language selection for book text hyphenation. */
enum class HyphenationMode {
  OFF,     ///< Do not hyphenate words.
  AUTO,    ///< Select a language automatically where possible.
  RUSSIAN, ///< Use Russian hyphenation.
  ENGLISH  ///< Use English hyphenation.
};

/** @brief Global typography choices for reflowable books. */
struct BookStylePreferences {
  bool enabled{true};                                 ///< Apply book typography preferences.
  std::uint32_t firstLineCells{3};                    ///< First-line indentation in terminal cells, from 0 to 8.
  std::uint32_t paragraphGapRows{1};                  ///< Space between paragraphs in terminal rows, from 0 to 2.
  std::uint32_t headingGapRows{1};                    ///< Space around headings in terminal rows, from 0 to 3.
  Alignment alignment{Alignment::JUSTIFY};            ///< Paragraph alignment.
  HyphenationMode hyphenation{HyphenationMode::AUTO}; ///< Hyphenation language policy.

  /** @param other Typography choices to compare.
   * @return True when all choices match.
   */
  bool operator==(const BookStylePreferences &other) const = default;
};
} // namespace reader
