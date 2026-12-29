// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <reader/graphic_font.hpp>
#include <reader/keymap.hpp>
#include <reader/theme.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <string_view>
#include <type_traits>

namespace reader {
/** @brief Scene-independent identity of a Settings option, retained across resize. */
enum class SettingKey {
  THEME,          ///< Committed Reader color mode.
  FORMULA_FONT,   ///< Bundled mathematical face.
  LABEL_FONT,     ///< Bundled graphical-label face.
  KEYMAP,         ///< Standard, Vim or Emacs key family.
  PAGES,          ///< Requested reading page count.
  READING_WIDTH,  ///< Reading column or available width.
  FOCUS_MARKER,   ///< Optional reading focus marker.
  ALIGNMENT,      ///< Current document paragraph alignment.
  IMAGES,         ///< Current document illustration visibility.
  BOOK_STYLE,     ///< Book-style or compact paragraph policy.
  BOOK_INDENT,    ///< New-book first-line indentation.
  PARAGRAPH_GAP,  ///< New-book paragraph separation.
  HEADING_GAP,    ///< New-book heading separation.
  HYPHENATION,    ///< New-book language pattern policy.
  BOOK_ALIGNMENT, ///< New-book paragraph alignment.
  SOURCE_WIDTH,   ///< Independently retained source width.
  SOURCE_NUMBERS, ///< Optional source line-number gutter.
  ENCODING,       ///< Explicit document decoding command.
  FIT,            ///< Fixed-page fitting command.
  ZOOM_IN,        ///< Fixed-page magnification command.
  ZOOM_OUT        ///< Fixed-page reduction command.
};

/** @brief Step a finite cyclic value without unsigned underflow.
 * @param current Current ordinal; out-of-range values recover to zero.
 * @param count Number of admitted values; zero yields zero.
 * @param direction Negative selects the predecessor, positive the successor, zero preserves the ordinal.
 * @return An admitted ordinal, or zero when no values are available.
 */
constexpr std::size_t stepSettingIndex(std::size_t current, std::size_t count, int direction) noexcept {
  if (!count || current >= count)
    return 0;

  if (!direction)
    return current;

  return direction < 0 ? (current ? current - 1 : count - 1) : (current + 1 == count ? 0 : current + 1);
}

/** @brief Step explicitly ordered enum choices without depending on enum ordinals.
 * @tparam Value Enum describing one finite setting.
 * @tparam COUNT Positive number of supported choices.
 * @param current Current value; unrecognized values recover to the first choice.
 * @param choices Explicit application order.
 * @param direction Negative selects the predecessor, positive the successor, zero preserves a valid value.
 * @return Supported value in the requested direction.
 */
template <class Value, std::size_t COUNT>
  requires(std::is_enum_v<Value> && COUNT > 0)
constexpr Value stepSettingChoice(Value current, const std::array<Value, COUNT> &choices, int direction) noexcept {
  const auto found = std::find(choices.begin(), choices.end(), current);

  if (found == choices.end())
    return choices.front();

  return choices[stepSettingIndex(static_cast<std::size_t>(found - choices.begin()), COUNT, direction)];
}

/** @param mode Committed color mode. @return Compact current-value caption, retaining Auto explicitly. */
constexpr std::string_view settingThemeName(ThemeMode mode) noexcept {
  switch (mode) {
  case ThemeMode::AUTO:
    return "Auto";
  case ThemeMode::LIGHT:
    return "Light";
  case ThemeMode::PAPER:
    return "Paper";
  case ThemeMode::DARK:
    return "Dark";
  case ThemeMode::MIDNIGHT:
    return "Midnight";
  }

  return {};
}

/** @param profile Active key family. @return Human-facing current-value caption. */
constexpr std::string_view settingKeymapName(KeymapProfile profile) noexcept {
  switch (profile) {
  case KeymapProfile::STANDARD:
    return "Standard";
  case KeymapProfile::VIM:
    return "Vim";
  case KeymapProfile::EMACS:
    return "Emacs";
  }

  return {};
}

/** @param font Trusted bundled face. @return Compact face family; full Noto names remain in the font documentation. */
constexpr std::string_view settingFontName(GraphicFont font) noexcept {
  switch (font) {
  case GraphicFont::SERIF:
    return "Serif";
  case GraphicFont::SANS:
    return "Sans";
  case GraphicFont::MONO:
    return "Mono";
  }

  return {};
}
} // namespace reader
