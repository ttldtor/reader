// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <reader_diagrams/reader_diagrams.hpp>
#include <string>
#include <vector>

namespace tree_tests {
inline void require(bool condition, const char *message) {
  if (!condition) {
    std::cerr << "tree: " << message << '\n';
    std::exit(1);
  }
}

struct Rectangle {
  int x{};
  int y{};
  int right{};
  int bottom{};
};

inline std::vector<Rectangle> rectangles(const portals::RasterImage &image, portals::drawing::Color foreground) {
  const int width = image.extent().width;
  const int height = image.extent().height;
  const auto pixels = image.pixels();
  const auto ink = [&](int x, int y) {
    const auto at = (static_cast<std::size_t>(y) * width + x) * 3;

    return pixels[at] == foreground.red && pixels[at + 1] == foreground.green && pixels[at + 2] == foreground.blue;
  };
  std::vector<Rectangle> found;

  // Find complete rectangles in raster pixels, independently of layout positions.
  // Connectors cannot form a box with two long horizontal and vertical sides.
  for (int y = 0; y + 20 < height; ++y) {
    for (int x = 0; x + 20 < width; ++x) {
      if (!ink(x, y) || (x != 0 && ink(x - 1, y))) {
        continue;
      }

      int right = x;

      while (right + 1 < width && ink(right + 1, y)) {
        ++right;
      }

      if (right - x < 20) {
        continue;
      }

      for (int bottom = y + 20; bottom < height; ++bottom) {
        bool box = true;

        for (int row = y + 1; row <= bottom; ++row) {
          if (!ink(x, row) || !ink(right, row)) {
            box = false;
            break;
          }
        }

        if (!box) {
          break;
        }

        for (int col = x; col <= right; ++col) {
          if (!ink(col, bottom)) {
            box = false;
            break;
          }
        }

        if (box) {
          found.push_back({x, y, right, bottom});
          break;
        }
      }

      x = right;
    }
  }

  return found;
}

inline void checkPixels(const portals::RasterImage &image, std::size_t count, portals::drawing::Color foreground,
                        portals::drawing::Color fill) {
  const auto boxes = rectangles(image, foreground);

  require(boxes.size() == count, "all node rectangles remain visible without clipping");

  for (std::size_t i = 0; i < boxes.size(); ++i) {
    const auto &a = boxes[i];

    require(a.x > 0 && a.y > 0 && a.right + 1 < image.extent().width && a.bottom + 1 < image.extent().height,
            "node borders remain inside the prepared extent");

    for (std::size_t j = i + 1; j < boxes.size(); ++j) {
      const auto &b = boxes[j];

      require(a.right < b.x || b.right < a.x || a.bottom < b.y || b.bottom < a.y, "node rectangles do not overlap");
    }

    int left = a.right;
    int right = a.x;
    int top = a.bottom;
    int bottom = a.y;
    const auto pixels = image.pixels();

    for (int y = a.y + 2; y < a.bottom - 1; ++y) {
      for (int x = a.x + 2; x < a.right - 1; ++x) {
        const auto at = (static_cast<std::size_t>(y) * image.extent().width + x) * 3;

        if (pixels[at] != fill.red || pixels[at + 1] != fill.green || pixels[at + 2] != fill.blue) {
          left = std::min(left, x);
          right = std::max(right, x);
          top = std::min(top, y);
          bottom = std::max(bottom, y);
        }
      }
    }

    require(left <= right && top <= bottom, "every node contains visible label ink");
    require(std::abs((left + right) - (a.x + a.right)) <= 3 && std::abs((top + bottom) - (a.y + a.bottom)) <= 3,
            "visible label ink remains centered in both axes");
  }
}

inline void matrix(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  using namespace reader_diagrams;
  const std::string source =
    "flowchart LR\n R[Library] --> A[Fiction]\n R --> B[Science]\n A --> C[Novel]\n A --> D[Stories]";
  const auto initial = budget->usage().bytes;
  std::size_t combinations{};

  require(validateMermaid(source, 4096, 8).has_value(), "branching tree syntax");
  require(validateMermaid("graph TD\n C[Child]\n A[Root] --> B[Other]\n A --> C", 4096, 8).has_value(),
          "standalone declarations and forward references");
  require(validateMermaid("graph TB\n A[Root] --> B\n A[Root] --> C", 4096, 3).has_value(),
          "consistent repeated labels do not consume additional node capacity");

  for (const auto *invalid :
       {"graph TB\n A --> B\n C --> D", "graph TB\n A --> B\n A[Other] --> C\n A[Again]",
        "graph TB\n A --> B\n B --> A", "graph TB\n R --> S\n A --> B\n B --> A",
        "graph TB\n A --> B\n A --> C\n C --> B", "graph TB\n A --> A", "graph TB\n A --> B\n A --> B",
        "graph TB\n A --> B\n Z", "graph TB\n A --> B C", "graph TB\n A --> B\n C -->", "graph TB\n A --> B & C"}) {
    require(!validateMermaid(invalid, 4096, 16), "invalid topology or syntax is rejected rather than approximated");
  }

  require(!validateMermaid(source, 4096, 4), "distinct node limit applies to branches");
  require(!validateMermaid(source, source.size() - 1, 8), "input byte limit applies before graph parsing");

  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                             portals::drawing::Font::builtinMono}) {
    auto font = factory(budget);

    require(font.has_value(), "font admission");

    for (const bool dark : {false, true}) {
      Options options;
      options.foreground = dark ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};
      options.fill = dark ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};

      for (const auto *direction : {"LR", "TB", "TD"}) {
        auto text = source;
        text.replace(text.find("LR"), 2, direction);

        for (const int width : {180, 320, 1120}) {
          options.maxWidth = width;

          auto prepared = prepareMermaid(text, *font, budget, options);

          require(prepared.has_value(), "tree fits narrow, intermediate and wide layouts");
          require(prepared->extent.width <= width && prepared->extent.height <= options.maxHeight,
                  "layout respects configured pixel bounds");

          auto image = prepared->scene.render(raster, prepared->extent, options.fill);

          require(image.has_value(), "tree rasterization");
          checkPixels(*image, 5, options.foreground, options.fill);
          ++combinations;
        }
      }

      options.maxWidth = 1120;

      auto utf8 =
        prepareMermaid("graph TB\n A[\"Книги\"] --> B[\"Проза\"]\n A --> C[\"Наука\"]", *font, budget, options);

      require(utf8.has_value(), "UTF-8 branching labels use existing supported quoted syntax");

      auto image = utf8->scene.render(raster, utf8->extent, options.fill);

      require(image.has_value(), "UTF-8 tree rasterization");
      checkPixels(*image, 3, options.foreground, options.fill);
    }

    Options tiny;
    tiny.maxWidth = 40;
    auto tooNarrow = prepareMermaid(source, *font, budget, tiny);

    require(!tooNarrow && tooNarrow.error() == Error::LIMIT, "irreducible width returns LIMIT without dropping nodes");
    tiny.maxWidth = 1200;
    tiny.maxHeight = 20;

    auto tooShort = prepareMermaid(source, *font, budget, tiny);

    require(!tooShort && tooShort.error() == Error::LIMIT, "height limit remains enforced");

    auto star = std::string("flowchart LR\n");

    for (int i = 0; i < 31; ++i) {
      star += "R[Root] --> N" + std::to_string(i) + "[Leaf]\n";
    }

    auto fanout = prepareMermaid(star, *font, budget);

    require(fanout.has_value(), "large fan-out uses bounded compact layout");

    auto image = fanout->scene.render(raster, fanout->extent, {});

    require(image.has_value(), "large fan-out scene fits command capacity");
    checkPixels(*image, 32, Options{}.foreground, Options{}.fill);

    auto deep = std::string("flowchart TB\n R[Root] --> Side[Side]\n R --> N0[Level]\n");

    for (int i = 0; i < 10; ++i) {
      deep += "N" + std::to_string(i) + " --> N" + std::to_string(i + 1) + "[Level]\n";
    }

    Options deepOptions;
    deepOptions.maxWidth = 180;
    auto depth = prepareMermaid(deep, *font, budget, deepOptions);

    require(depth.has_value(), "deep unequal tree preserves all levels within narrow width");

    auto depthImage = depth->scene.render(raster, depth->extent, deepOptions.fill);

    require(depthImage.has_value(), "deep tree rasterization");
    checkPixels(*depthImage, 13, deepOptions.foreground, deepOptions.fill);
  }

  require(budget->usage().bytes == initial, "tree scenes, raster and temporary workspace release all credits");

  auto font = portals::drawing::Font::builtinSerif(budget);
  auto borrowed = source;
  auto prepared = prepareMermaid(borrowed, *font, budget);

  require(prepared.has_value(), "owned scene preparation");
  borrowed.assign(borrowed.size(), '?');
  font = std::unexpected(portals::drawing::Error::INVALID_ARGUMENT);

  auto image = prepared->scene.render(raster, prepared->extent, {});

  require(image.has_value(), "prepared tree retains copied labels and font lease after source mutation");

  std::stop_source cancelled;
  cancelled.request_stop();
  auto stopped =
    prepareMermaid(source, *portals::drawing::Font::builtinSerif(budget), budget, {}, cancelled.get_token());

  require(!stopped && stopped.error() == Error::CANCELLED, "cancelled tree preparation publishes no scene");
  std::cout << "tree complexity matrix: " << combinations << " face/palette/direction/width combinations\n";
}
} // namespace tree_tests
