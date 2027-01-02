// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#pragma once
#include "content.hpp"
#include <span>

namespace reader_pdf::detail {
// Approximate process inks in RGB using 81 measured swatches. Each swatch is
// the center pixel of a solid DeviceCMYK rectangle rendered by Reader's
// reference renderer (PDFium 8244, 144 dpi). Each ink takes 0, 0.5 or 1,
// cyan changing fastest and black slowest. No embedded profiles are evaluated.
inline Color processColor(std::span<const double> inks) {
  constexpr static Color patches[] = {
    {255, 255, 255}, {107, 207, 246}, {0, 174, 239},
    {244, 153, 194}, {135, 129, 189}, {0, 114, 188},
    {237, 2, 140}, {144, 38, 143}, {46, 48, 146},
    {255, 247, 154}, {128, 202, 156}, {0, 169, 157},
    {246, 151, 122}, {142, 128, 124}, {1, 112, 126},
    {238, 16, 89}, {147, 43, 96}, {52, 52, 100},
    {255, 241, 1}, {139, 198, 62}, {0, 165, 79},
    {247, 147, 29}, {147, 127, 58}, {1, 111, 69},
    {238, 29, 35}, {150, 46, 51}, {54, 53, 57},
    {147, 149, 152}, {60, 123, 147}, {0, 105, 145},
    {143, 89, 115}, {79, 74, 114}, {0, 64, 113},
    {141, 0, 82}, {86, 0, 84}, {17, 6, 88},
    {150, 145, 91}, {71, 120, 92}, {0, 102, 93},
    {144, 86, 69}, {82, 74, 71}, {0, 64, 73},
    {139, 1, 47}, {86, 5, 52}, {19, 15, 56},
    {150, 141, 0}, {75, 117, 32}, {0, 101, 46},
    {144, 85, 0}, {83, 73, 23}, {0, 63, 34},
    {139, 2, 2}, {85, 13, 14}, {22, 19, 23},
    {35, 31, 32}, {0, 21, 34}, {0, 4, 36},
    {35, 0, 7}, {0, 0, 13}, {0, 0, 15},
    {21, 0, 0}, {0, 0, 0}, {0, 0, 1},
    {30, 27, 1}, {0, 21, 4}, {0, 4, 6},
    {32, 0, 0}, {0, 0, 0}, {0, 0, 0},
    {21, 0, 0}, {0, 0, 0}, {0, 0, 0},
    {25, 26, 0}, {0, 19, 0}, {0, 4, 0},
    {27, 0, 0}, {0, 0, 0}, {0, 0, 0},
    {23, 0, 0}, {0, 0, 0}, {0, 0, 0},
  };

  std::size_t base{};
  std::size_t stride = 1;
  std::array<double, 4> fraction{};
  for (std::size_t i = 0; i < fraction.size(); ++i) {
    const auto value = 2 * std::clamp(inks[i], 0.0, 1.0);
    const auto cell = value >= 1 ? 1u : 0u;
    fraction[i] = value - cell;
    base += stride * cell;
    stride *= 3;
  }

  Color color;
  for (std::size_t channel = 0; channel < color.size(); ++channel) {
    const auto cyan = [&](std::size_t index) {
      const auto a = patches[index][channel];
      return a + fraction[0] * (patches[index + 1][channel] - a);
    };
    const auto magenta = [&](std::size_t index) {
      const auto a = cyan(index);
      return a + fraction[1] * (cyan(index + 3) - a);
    };
    const auto yellow = [&](std::size_t index) {
      const auto a = magenta(index);
      return a + fraction[2] * (magenta(index + 9) - a);
    };
    const auto a = yellow(base);
    // A sample on a black-ink grid plane needs only that plane.
    const auto value = fraction[3] == 0 ? a : a + fraction[3] * (yellow(base + 27) - a);
    color[channel] = static_cast<std::uint8_t>(value + 0.5);
  }

  return color;
}
// One-based indices of authored process inks in the native CMYK model.
// Zero denotes a regular device color space with no remapping.
using InkOrder = std::array<unsigned char, 4>;

inline Color processChannels(const InkOrder &order, std::span<const double> inputs) {
  std::array<double, 4> inks{};
  for (std::size_t n = 0; n < inputs.size(); ++n) {
    inks[order[n] - 1] = inputs[n];
  }

  return processColor(inks);
}
} // namespace reader_pdf::detail
