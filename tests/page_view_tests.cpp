// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include <iostream>
#include <limits>
#include <reader/image.hpp>
#include <reader/page_view.hpp>
#include <stdexcept>
using namespace reader;

void check(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}

int main() {
  try {
    auto fit = pageViewGeometry({100, 200}, {300, 300}, {});

    check(fit.scaled.width == 150 && fit.scaled.height == 300 && fit.left == 75,
          "Fit-page preserves aspect and centers");

    auto width = pageViewGeometry({100, 200}, {300, 300}, {PageFit::WIDTH, 100, 999, 999});

    check(width.scaled.width == 300 && width.sourceX == 0 && width.sourceY == 300, "Fit-width pan clamps");

    auto zoom = pageViewGeometry({100, 100}, {50, 40}, {PageFit::ACTUAL, 200, 125, 150});

    check(zoom.scaled.width == 200 && zoom.visible.width == 50 && zoom.sourceX == 125 && zoom.sourceY == 150,
          "Zoom produces a visible subrectangle");
    const RgbImage image{{2, 2}, {255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255}};

    auto crop = scaleCrop(image, {2, 2}, 1, 0, {1, 2});

    check(crop.size.width == 1 && crop.pixels == std::vector<std::uint8_t>({0, 255, 0, 255, 255, 255}),
          "Horizontal crop samples the requested column");

    auto huge = scaleCrop(image, {100000, 100000}, 99999, 99999, {1, 1});

    check(huge.pixels == std::vector<std::uint8_t>({255, 255, 255}),
          "A tiny crop does not allocate the full zoomed page");
    bool invalid{};
    try {
      (void)scaleCrop(image, {2, 2}, 2, 0, {1, 1});
    } catch (const ReaderError &) {
      invalid = true;
    }
    check(invalid, "Out-of-page horizontal crop rejected");
    const auto spread = pageSpreadGeometry({2, 2}, PixelSize{2, 1}, 1);

    check(spread.extent == PixelSize{5, 2} && spread.secondX == 3,
          "Spread retains original page dimensions and explicit gutter");
    const auto finalSpread = pageSpreadGeometry({2, 2}, std::nullopt, 1);

    check(finalSpread.extent == PixelSize{5, 2}, "Odd final page retains the right-hand slot width");
    const RgbImage left{{2, 2}, {255, 0, 0, 255, 0, 0, 255, 0, 0, 255, 0, 0}};
    const RgbImage right{{2, 1}, {0, 255, 0, 0, 255, 0}};
    const portals::RgbColor paper{12, 24, 36};
    const auto composed = pageSpreadCrop(left, &right, {5, 2}, 0, 0, {5, 2}, 1, paper);
    const std::vector<std::uint8_t> expected{255, 0, 0, 255, 0, 0, 12, 24, 36, 0,  255, 0,  0,  255, 0,
                                             255, 0, 0, 255, 0, 0, 12, 24, 36, 12, 24,  36, 12, 24,  36};

    check(composed.pixels == expected, "Visible spread joins adjacent pages and fills the gutter and shorter page");
    const auto finalTile = pageSpreadCrop(left, nullptr, {5, 2}, 3, 0, {2, 2}, 1, paper);

    check(finalTile.pixels == std::vector<std::uint8_t>({12, 24, 36, 12, 24, 36, 12, 24, 36, 12, 24, 36}),
          "Odd final page leaves the missing right page blank");
    const auto tinySpread = pageSpreadCrop(left, &left, {500000, 200000}, 400000, 100000, {1, 1}, 1, paper);

    check(tinySpread.pixels == std::vector<std::uint8_t>({255, 0, 0}),
          "A tiny spread crop never materializes the complete zoomed spread");
    invalid = false;

    try {
      (void)pageSpreadGeometry({std::numeric_limits<int>::max(), 2}, PixelSize{2, 2}, 1);
    } catch (const ReaderError &) {
      invalid = true;
    }

    check(invalid, "Overflowing combined spread extent rejected");
    invalid = false;

    try {
      (void)pageSpreadCrop(left, &right, {5, 2}, 4, 0, {2, 1}, 1, paper);
    } catch (const ReaderError &) {
      invalid = true;
    }

    check(invalid, "Out-of-spread crop rejected");
    std::cout << "Page viewport tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
