// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "reader/theme.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <iterator>
#include <stdexcept>

namespace {
using namespace reader;
using portals::RgbColor;

void check(bool value, const char *message) {
  if (!value) {
    throw std::runtime_error(message);
  }
}

double luminance(RgbColor color) {
  const auto channel = [](unsigned char value) {
    const auto v = static_cast<double>(value) / 255.0;
    return v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * channel(color.red) + 0.7152 * channel(color.green) + 0.0722 * channel(color.blue);
}

bool readable(RgbColor color, RgbColor background) {
  const auto a = luminance(color), b = luminance(background);
  return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05) >= 4.5;
}

void checkPalette(const ThemePalette &palette) {
  check(readable(palette.foreground, palette.background), "Paper contrast too low");
  check(readable(palette.inlineCode, palette.codeSurface), "Inline code contrast too low");
  check(readable(palette.accent, palette.background) && readable(palette.accent, palette.codeSurface),
        "Link contrast too low");
  check(readable(palette.searchForeground, palette.searchBackground), "Search contrast too low");
  check(readable(palette.foreground, palette.selection), "Selection contrast too low");
  check(readable(palette.background, palette.accent), "Focus contrast too low");
  for (auto color : palette.codeColors) {
    check(readable(color, palette.codeSurface), "Code token contrast too low");
  }
}

void distinctCodeRoles() {
  for (const auto mode : {ThemeMode::LIGHT, ThemeMode::PAPER, ThemeMode::DARK, ThemeMode::MIDNIGHT}) {
    const auto palette = resolveReaderTheme(mode);
    constexpr CodeToken ROLES[]{CodeToken::KEYWORD, CodeToken::TYPE, CodeToken::NUMBER, CodeToken::COMMENT,
                                CodeToken::STRING};

    for (std::size_t first = 0; first < std::size(ROLES); ++first) {
      const auto color = palette.codeColors[static_cast<std::size_t>(ROLES[first])];

      check(readable(color, palette.codeSurface), "Syntax role lost required text contrast");

      for (std::size_t next = first + 1; next < std::size(ROLES); ++next) {
        check(color != palette.codeColors[static_cast<std::size_t>(ROLES[next])],
              "Readable syntax role colors collapsed to one fallback color");
      }
    }
  }
}

void visibleSelection() {
  const RgbColor black{0, 0, 0};
  for (const auto background : {RgbColor{223, 142, 29}, RgbColor{204, 208, 218}, black, RgbColor{255, 255, 255},
                                RgbColor{117, 117, 117}, RgbColor{118, 118, 118}}) {
    const auto palette = resolveReaderTheme(ThemeMode::AUTO, black, background);
    checkPalette(palette);
    check(palette.selection != palette.background, "Selection disappeared against paper");
    check(palette.searchBackground != palette.background && palette.searchBackground != palette.codeSurface,
          "Search disappeared against paper or code");
    const auto selectionRatio = (std::max(luminance(palette.selection), luminance(background)) + 0.05) /
                                (std::min(luminance(palette.selection), luminance(background)) + 0.05);
    const auto searchRatio = (std::max(luminance(palette.searchBackground), luminance(background)) + 0.05) /
                             (std::min(luminance(palette.searchBackground), luminance(background)) + 0.05);
    check(selectionRatio >= 1.3 && searchRatio >= 1.3, "Selection surface separation too low");
  }
}

void constrainedSelectionForeground() {
  const RgbColor black{0, 0, 0}, white{255, 255, 255};
  for (const auto &[foreground, background] : {
         std::pair{RgbColor{119, 119, 119}, black},
         std::pair{RgbColor{116, 116, 116}, white},
         std::pair{RgbColor{118, 118, 118}, white},
       }) {
    const auto palette = resolveReaderTheme(ThemeMode::AUTO, foreground, background);

    check(palette.background == background, "AUTO discarded the terminal background");
    checkPalette(palette);
    check(palette.selection != background, "AUTO selection disappeared");
    const auto ratio = (std::max(luminance(palette.selection), luminance(background)) + 0.05) /
                       (std::min(luminance(palette.selection), luminance(background)) + 0.05);
    check(ratio >= 1.3, "AUTO selection surface separation too low");
  }
}

void contracts() {
  check(parseThemeMode("auto") == ThemeMode::AUTO && parseThemeMode("light") == ThemeMode::LIGHT &&
          parseThemeMode("dark") == ThemeMode::DARK && parseThemeMode("paper") == ThemeMode::PAPER &&
          parseThemeMode("midnight") == ThemeMode::MIDNIGHT && !parseThemeMode("unknown"),
        "Invalid mode parsing");
  for (auto mode : {ThemeMode::AUTO, ThemeMode::LIGHT, ThemeMode::DARK, ThemeMode::PAPER, ThemeMode::MIDNIGHT}) {
    check(parseThemeMode(themeModeName(mode)) == mode, "Theme mode did not round-trip");
  }
  const auto dark = resolveReaderTheme(ThemeMode::DARK);
  const auto light = resolveReaderTheme(ThemeMode::LIGHT);
  const auto paper = resolveReaderTheme(ThemeMode::PAPER);
  const auto midnight = resolveReaderTheme(ThemeMode::MIDNIGHT);
  check(paper != light && midnight != dark && paper.background != light.background &&
          midnight.background != dark.background,
        "New themes must remain distinct from the original palettes");
  check(dark != light && resolveReaderTheme(ThemeMode::AUTO) == dark, "Dark fallback changed");
  check(resolveReaderTheme(ThemeMode::AUTO, RgbColor{1, 2, 3}, {}) == dark &&
          resolveReaderTheme(ThemeMode::AUTO, {}, RgbColor{1, 2, 3}) == dark,
        "Partial defaults were used");
  const RgbColor foreground{230, 230, 230}, background{20, 22, 24};
  const auto automatic = resolveReaderTheme(ThemeMode::AUTO, foreground, background);
  check(automatic.foreground == foreground && automatic.background == background, "AUTO discarded valid colors");
  const RgbColor white{255, 255, 255};
  const auto corrected = resolveReaderTheme(ThemeMode::AUTO, white, white);
  check(corrected.background == white && corrected.foreground != white, "Unreadable foreground was not corrected");
  check(resolveReaderTheme(ThemeMode::LIGHT, foreground, background) == light &&
          resolveReaderTheme(ThemeMode::DARK, white, white) == dark &&
          resolveReaderTheme(ThemeMode::PAPER, foreground, background) == paper &&
          resolveReaderTheme(ThemeMode::MIDNIGHT, white, white) == midnight,
        "Manual mode used terminal colors");
  for (const auto &colors : {dark, light, paper, midnight, automatic, corrected}) {
    checkPalette(colors);
    const auto tokens = readerThemeTokens(colors);
    check(tokens.foreground == colors.foreground && tokens.background == colors.background &&
            tokens.accent == colors.accent,
          "Portals tokens diverged");
  }
}
} // namespace

int main() {
  try {
    distinctCodeRoles();
    contracts();
    visibleSelection();
    constrainedSelectionForeground();
    std::cout << "Reader theme contracts passed\n";
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
