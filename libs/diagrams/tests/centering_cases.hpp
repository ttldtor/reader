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
#include <string_view>
#include <utility>
#include <vector>

namespace centering_tests {
struct Box {
  int left, top, right, bottom;
};

inline void require(bool value, const char *message) {
  if (!value) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

inline bool sameColor(const portals::RasterImage &image, int x, int y, portals::drawing::Color color) {
  const auto pixels = image.pixels();
  const auto at = static_cast<std::size_t>(y) * image.stride() + static_cast<std::size_t>(x) * 3;

  return pixels[at] == color.red && pixels[at + 1] == color.green && pixels[at + 2] == color.blue;
}

// Connected fill regions reveal the actual node interiors in either orientation.
// A distinct diagnostic background excludes the canvas; text becomes interior holes.
inline std::vector<Box> nodeInteriors(const portals::RasterImage &image, portals::drawing::Color fill) {
  const int width = image.extent().width, height = image.extent().height;
  std::vector<unsigned char> visited(static_cast<std::size_t>(width) * height);
  std::vector<std::size_t> pending;
  std::vector<Box> result;

  for (int y = 0; y < height; ++y) {
    for (int x = 0; x < width; ++x) {
      const auto start = static_cast<std::size_t>(y) * width + x;

      if (visited[start] || !sameColor(image, x, y, fill))
        continue;

      Box box{x, y, x + 1, y + 1};

      pending.clear();
      pending.push_back(start);
      visited[start] = true;

      for (std::size_t next = 0; next < pending.size(); ++next) {
        const auto position = pending[next];
        const int px = static_cast<int>(position % width), py = static_cast<int>(position / width);

        box.left = std::min(box.left, px);
        box.top = std::min(box.top, py);
        box.right = std::max(box.right, px + 1);
        box.bottom = std::max(box.bottom, py + 1);

        for (const auto [nx, ny] :
             {std::pair{px - 1, py}, std::pair{px + 1, py}, std::pair{px, py - 1}, std::pair{px, py + 1}}) {
          if (nx < 0 || ny < 0 || nx >= width || ny >= height)
            continue;

          const auto index = static_cast<std::size_t>(ny) * width + nx;

          if (!visited[index] && sameColor(image, nx, ny, fill)) {
            visited[index] = true;
            pending.push_back(index);
          }
        }
      }

      result.push_back(box);
    }
  }

  // Closed glyph counters have the same fill color but are fully contained in
  // the surrounding node region. Keep only maximal rectangles.
  std::vector<Box> nodes;

  for (const auto &box : result) {
    const bool contained = std::any_of(result.begin(), result.end(), [&](const Box &other) {
      return other.left <= box.left && other.top <= box.top && other.right >= box.right && other.bottom >= box.bottom &&
             (other.left < box.left || other.top < box.top || other.right > box.right || other.bottom > box.bottom);
    });

    if (!contained)
      nodes.push_back(box);
  }

  return nodes;
}

inline void checkCenters(const portals::RasterImage &image, portals::drawing::Color fill,
                         const std::vector<std::string> &labels, const portals::drawing::Font &font, double fontHeight,
                         std::string_view context) {
  const auto nodes = nodeInteriors(image, fill);

  require(nodes.size() == labels.size(), "all node interiors remain distinct and visible");

  for (std::size_t index = 0; index < nodes.size(); ++index) {
    const auto &node = nodes[index];
    Box ink{node.right, node.bottom, node.left, node.top};

    // Ignore the connector fringe within unchanged eight-pixel text padding.
    constexpr int CONNECTOR_GUARD_PIXELS = 2;

    for (int y = node.top + CONNECTOR_GUARD_PIXELS; y < node.bottom - CONNECTOR_GUARD_PIXELS; ++y) {
      for (int x = node.left + CONNECTOR_GUARD_PIXELS; x < node.right - CONNECTOR_GUARD_PIXELS; ++x) {
        if (!sameColor(image, x, y, fill)) {
          ink.left = std::min(ink.left, x);
          ink.top = std::min(ink.top, y);
          ink.right = std::max(ink.right, x + 1);
          ink.bottom = std::max(ink.bottom, y + 1);
        }
      }
    }

    require(ink.left < ink.right && ink.top < ink.bottom, "each visible label retains glyph ink");
    const auto metrics = font.measure(labels[index], fontHeight);

    require(metrics.has_value() && std::abs((ink.right - ink.left) - (metrics->inkRight - metrics->inkLeft)) <= 4 &&
              std::abs((ink.bottom - ink.top) - (metrics->inkBottom - metrics->inkTop)) <= 4,
            "the connector guard does not hide clipped or missing glyph ink");
    constexpr double CENTER_ROUNDING_PIXELS = 1.5;
    const double dx = std::abs((ink.left + ink.right) - (node.left + node.right)) / 2.0;
    const double dy = std::abs((ink.top + ink.bottom) - (node.top + node.bottom)) / 2.0;

    if (dx > CENTER_ROUNDING_PIXELS || dy > CENTER_ROUNDING_PIXELS)
      std::cerr << context << ": center deviation x=" << dx << " y=" << dy << " node=" << node.left << "," << node.top
                << "," << node.right << "," << node.bottom << " ink=" << ink.left << "," << ink.top << "," << ink.right
                << "," << ink.bottom << '\n';

    require(dx <= CENTER_ROUNDING_PIXELS, "visible label is horizontally centered in its actual node");
    require(dy <= CENTER_ROUNDING_PIXELS, "visible label is vertically centered in its actual node");
    require(ink.left > node.left && ink.top > node.top && ink.right < node.right && ink.bottom < node.bottom,
            "centered ink retains interior padding");
  }
}

inline void matrix(const std::shared_ptr<portals::SourceBudget> &budget, const portals::RasterContext &raster) {
  const std::array families{std::vector<std::string>{"i", "Wide caption 2026", "gyp"},
                            std::vector<std::string>{"HIT", "gyp", "    i"},
                            std::vector<std::string>{"Книга", "Ш", "длинная подпись"}};
  const portals::drawing::Color surface{7, 11, 13};
  const auto initial = budget->usage().bytes;
  std::size_t face{}, centered{}, limited{};

  for (const auto factory : {portals::drawing::Font::builtinSerif, portals::drawing::Font::builtinSans,
                             portals::drawing::Font::builtinMono}) {
    auto font = factory(budget);

    require(font.has_value(), "centering matrix font");

    for (const double size : {18.0, 24.0, 32.0}) {
      for (const bool dark : {false, true}) {
        reader_diagrams::Options options;

        options.fontHeight = size;
        options.foreground = dark ? portals::drawing::Color{216, 222, 233} : portals::drawing::Color{76, 79, 105};
        options.fill = dark ? portals::drawing::Color{46, 52, 64} : portals::drawing::Color{239, 241, 245};

        for (const auto &labels : families) {
          std::string chain;

          for (std::size_t i = 0; i < labels.size(); ++i) {
            if (i)
              chain += " --> ";

            chain += "N" + std::to_string(i) + "[\"" + labels[i] + "\"]";
          }

          options.maxWidth = 720;

          auto reference = reader_diagrams::prepareMermaid("flowchart TB\n" + chain, *font, budget, options);

          require(reference.has_value(), "reference node widths fit wide centering canvas");

          for (const int width : {180, 300, 720}) {
            options.maxWidth = width;

            for (const auto direction : {"TB", "LR"}) {
              auto prepared = reader_diagrams::prepareMermaid(std::string("flowchart ") + direction + "\n" + chain,
                                                              *font, budget, options);

              if (reference->extent.width > width) {
                require(!prepared && prepared.error() == reader_diagrams::Error::LIMIT,
                        "centering does not truncate a label wider than the viewport");
                ++limited;
                continue;
              }

              require(prepared.has_value(), "centering layout succeeds when each node fits");

              const auto image = prepared->scene.render(raster, prepared->extent, surface);
              const auto context = "face=" + std::to_string(face) + " size=" + std::to_string(size) +
                                   " width=" + std::to_string(width) + " direction=" + direction +
                                   " first=" + labels.front();

              require(image.has_value(), "centering matrix raster");
              checkCenters(*image, options.fill, labels, *font, size, context);
              ++centered;
            }
          }
        }
      }
    }

    ++face;
  }

  require(budget->usage().bytes == initial, "centering matrix releases font, scene and raster credits");
  std::cout << "centering matrix: " << centered << " centered layouts; " << limited << " explicit width limits\n";
}
} // namespace centering_tests
