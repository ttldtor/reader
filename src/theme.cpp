// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "reader/theme.hpp"
#include <algorithm>
#include <cmath>

namespace reader {
namespace {
using portals::RgbColor;

constexpr double MIN_TEXT_CONTRAST = 4.5;
constexpr RgbColor BLACK{0, 0, 0};
constexpr RgbColor WHITE{255, 255, 255};

double luminance(RgbColor color) noexcept {
  const auto channel = [](unsigned char value) {
    const auto linear = static_cast<double>(value) / 255.0;

    return linear <= 0.04045 ? linear / 12.92 : std::pow((linear + 0.055) / 1.055, 2.4);
  };

  return 0.2126 * channel(color.red) + 0.7152 * channel(color.green) + 0.0722 * channel(color.blue);
}

double contrast(RgbColor first, RgbColor second) noexcept {
  const auto a = luminance(first);
  const auto b = luminance(second);

  return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

RgbColor readable(RgbColor preferred, RgbColor background) noexcept {
  if (contrast(preferred, background) >= MIN_TEXT_CONTRAST) {
    return preferred;
  }

  return contrast(BLACK, background) >= contrast(WHITE, background) ? BLACK : WHITE;
}

// Preserve syntax hue when raising contrast. Replacing every insufficient
// role with one endpoint makes keyword/type/number/comment indistinguishable.
RgbColor readableCode(RgbColor preferred, RgbColor background) noexcept {
  if (contrast(preferred, background) >= MIN_TEXT_CONTRAST) {
    return preferred;
  }

  constexpr unsigned CHANNEL_MAX = 255;
  const auto endpoint = contrast(BLACK, background) >= contrast(WHITE, background) ? BLACK : WHITE;
  const auto blend = [&](unsigned amount) {
    const auto channel = [amount](unsigned first, unsigned last) {
      return static_cast<std::uint8_t>((first * (CHANNEL_MAX - amount) + last * amount + CHANNEL_MAX / 2) /
                                       CHANNEL_MAX);
    };

    return RgbColor{channel(preferred.red, endpoint.red), channel(preferred.green, endpoint.green),
                    channel(preferred.blue, endpoint.blue)};
  };
  unsigned first = 0;
  unsigned last = CHANNEL_MAX;

  // Along this endpoint blend the failed starting contrast reaches the
  // threshold once; retain the least adjustment at the RGB byte precision.
  while (first < last) {
    const auto middle = first + (last - first) / 2;

    if (contrast(blend(middle), background) >= MIN_TEXT_CONTRAST) {
      last = middle;
    } else {
      first = middle + 1;
    }
  }

  return blend(first);
}

// A selected surface must remain visible even when the source was already bold.
// Keep the requested surface when possible, otherwise find the nearest blend
// toward either endpoint that preserves the required foreground contrast.
std::optional<RgbColor> distinctSurface(RgbColor preferred, RgbColor paper, RgbColor other,
                                        std::optional<RgbColor> requiredForeground = {}) noexcept {
  constexpr double MIN_SURFACE_CONTRAST = 1.3;
  const auto suitable = [&](RgbColor color) {
    return contrast(color, paper) >= MIN_SURFACE_CONTRAST && contrast(color, other) >= MIN_SURFACE_CONTRAST &&
           (!requiredForeground || contrast(color, *requiredForeground) >= MIN_TEXT_CONTRAST);
  };

  if (suitable(preferred)) {
    return preferred;
  }

  const auto blend = [](RgbColor from, RgbColor to, unsigned amount) {
    const auto channel = [amount](unsigned first, unsigned last) {
      return static_cast<std::uint8_t>((first * (255 - amount) + last * amount + 127) / 255);
    };

    return RgbColor{channel(from.red, to.red), channel(from.green, to.green), channel(from.blue, to.blue)};
  };

  for (unsigned amount = 1; amount <= 255; ++amount) {
    for (const auto endpoint : {BLACK, WHITE}) {
      const auto candidate = blend(paper, endpoint, amount);

      if (suitable(candidate)) {
        return candidate;
      }
    }
  }

  return {};
}

ThemePalette palette(bool light, RgbColor foreground, RgbColor background,
                     std::optional<RgbColor> codeBackground = {}) noexcept {
  ThemePalette result;

  result.background = background;
  result.foreground = readable(foreground, background);
  result.accent = readable(light ? RgbColor{30, 102, 153} : RgbColor{136, 192, 208}, background);
  result.muted = readable(light ? RgbColor{108, 111, 133} : RgbColor{146, 156, 175}, background);
  result.heading = readable(light ? RgbColor{114, 40, 130} : RgbColor{180, 142, 173}, background);
  result.codeSurface = codeBackground.value_or(light ? RgbColor{230, 233, 239} : RgbColor{59, 66, 82});
  const auto preferredSelection = light ? RgbColor{204, 208, 218} : RgbColor{67, 76, 94};
  auto selected = distinctSurface(preferredSelection, background, background, result.foreground);

  if (!selected) {
    // Endpoint foreground guarantees room for a distinct, readable selection.
    result.foreground = readable(background, background);
    selected = distinctSurface(preferredSelection, background, background, result.foreground);
  }

  result.selection = *selected;
  const auto preferredSearch = light ? RgbColor{223, 142, 29} : RgbColor{235, 203, 139};
  auto search = distinctSurface(preferredSearch, background, result.codeSurface);

  if (!search) {
    result.codeSurface = background;
    search = distinctSurface(preferredSearch, background, background);
  }

  result.searchBackground = *search;
  result.searchForeground = readable(BLACK, result.searchBackground);
  result.inlineCode = readable(light ? RgbColor{148, 88, 0} : RgbColor{235, 203, 139}, result.codeSurface);
  result.codeColors.fill(readable(result.foreground, result.codeSurface));

  const auto assign = [&](CodeToken token, RgbColor color) {
    result.codeColors[static_cast<std::size_t>(token)] = readableCode(color, result.codeSurface);
  };

  const auto keyword = light ? RgbColor{136, 57, 162} : RgbColor{180, 142, 173};
  const auto type = light ? RgbColor{30, 102, 153} : RgbColor{129, 161, 193};
  const auto function = light ? RgbColor{23, 118, 130} : RgbColor{136, 192, 208};
  const auto string = light ? RgbColor{64, 128, 45} : RgbColor{163, 190, 140};
  const auto number = light ? RgbColor{185, 71, 34} : RgbColor{208, 135, 112};
  const auto comment = light ? RgbColor{108, 111, 133} : RgbColor{146, 156, 175};
  const auto error = light ? RgbColor{180, 35, 55} : RgbColor{191, 97, 106};

  for (const auto token : {CodeToken::KEYWORD, CodeToken::PREPROCESSOR}) {
    assign(token, keyword);
  }

  for (const auto token : {CodeToken::TYPE, CodeToken::TAG}) {
    assign(token, type);
  }

  for (const auto token : {CodeToken::FUNCTION, CodeToken::ATTRIBUTE, CodeToken::DIFF_HEADER}) {
    assign(token, function);
  }

  for (const auto token : {CodeToken::STRING, CodeToken::DIFF_ADDED}) {
    assign(token, string);
  }

  for (const auto token : {CodeToken::ERROR, CodeToken::DIFF_REMOVED}) {
    assign(token, error);
  }

  assign(CodeToken::NUMBER, number);
  assign(CodeToken::COMMENT, comment);
  assign(CodeToken::VARIABLE, result.inlineCode);
  assign(CodeToken::PROMPT, function);

  return result;
}
} // namespace

std::optional<ThemeMode> parseThemeMode(std::string_view text) noexcept {
  if (text == "auto") {
    return ThemeMode::AUTO;
  }

  if (text == "light") {
    return ThemeMode::LIGHT;
  }

  if (text == "dark") {
    return ThemeMode::DARK;
  }

  if (text == "paper") {
    return ThemeMode::PAPER;
  }

  if (text == "midnight") {
    return ThemeMode::MIDNIGHT;
  }

  return {};
}

std::string_view themeModeName(ThemeMode mode) noexcept {
  switch (mode) {
  case ThemeMode::AUTO:
    return "auto";
  case ThemeMode::LIGHT:
    return "light";
  case ThemeMode::DARK:
    return "dark";
  case ThemeMode::PAPER:
    return "paper";
  case ThemeMode::MIDNIGHT:
    return "midnight";
  }

  return {};
}

ThemePalette resolveReaderTheme(ThemeMode mode, std::optional<RgbColor> terminalForeground,
                                std::optional<RgbColor> terminalBackground) noexcept {
  if (mode == ThemeMode::AUTO && terminalForeground && terminalBackground) {
    const bool light = contrast(BLACK, *terminalBackground) >= contrast(WHITE, *terminalBackground);
    auto result = palette(light, *terminalForeground, *terminalBackground);

    // Auto must retain the terminal surface instead of introducing a conflicting block.
    result.codeSurface = *terminalBackground;
    auto search = distinctSurface(result.searchBackground, result.background, result.codeSurface);

    result.searchBackground = *search;
    result.searchForeground = readable(BLACK, result.searchBackground);

    for (auto &color : result.codeColors) {
      color = readableCode(color, result.codeSurface);
    }

    result.inlineCode = readable(result.inlineCode, result.codeSurface);

    return result;
  }

  if (mode == ThemeMode::PAPER) {
    return palette(true, {72, 57, 45}, {250, 244, 227}, RgbColor{236, 226, 205});
  }

  if (mode == ThemeMode::MIDNIGHT) {
    return palette(false, {221, 226, 229}, {16, 19, 25}, RgbColor{35, 38, 47});
  }

  const bool light = mode == ThemeMode::LIGHT;

  return light ? palette(true, {76, 79, 105}, {239, 241, 245}) : palette(false, {216, 222, 233}, {46, 52, 64});
}

portals::ThemeTokens readerThemeTokens(const ThemePalette &palette) noexcept {
  return {palette.foreground, palette.background, palette.accent, palette.muted, palette.selection, palette.heading};
}
} // namespace reader
