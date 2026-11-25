// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include <iostream>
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
    std::cout << "Page viewport tests passed\n";

    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';

    return 1;
  }
}
